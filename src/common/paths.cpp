#include "paths.h"
#include <sddl.h>
#include <shlobj.h>
#include <vector>
#include "utf.h"

namespace kokoro_sapi {

namespace {
bool is_separator(wchar_t c) { return c == L'\\' || c == L'/'; }

// `text` in the ANSI code page; `lossy` is set when a character has no exact equivalent there.
std::string to_acp(const std::wstring& text, bool& lossy) {
    lossy = false;
    if (text.empty()) return {};
    if (GetACP() == CP_UTF8) return to_utf8(text);   // UTF-8 keeps every character (and rejects the flags below)
    const int len = static_cast<int>(text.size());
    BOOL used_default = FALSE;
    const int n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, text.data(), len, nullptr, 0, nullptr, &used_default);
    if (n <= 0) { lossy = true; return {}; }
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, text.data(), len, out.data(), n, nullptr, &used_default);
    lossy = used_default != FALSE;
    return out;
}

std::wstring read_user_sid() {
    std::wstring sid;   // empty when unreadable: no stand-in SID (Windows rejects "S-0" in a DACL's SDDL)
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return sid;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);   // fails, saying how much it needs
    std::vector<BYTE> buffer(size);
    LPWSTR text = nullptr;
    if (size >= sizeof(TOKEN_USER) && GetTokenInformation(token, TokenUser, buffer.data(), size, &size) &&
        ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text) && text) {
        sid = text;
    }
    if (text) LocalFree(text);
    CloseHandle(token);
    return sid;
}
} // namespace

std::wstring module_directory(HMODULE module) {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (n == 0) return {};
        if (n < path.size()) { path.resize(n); break; }
        if (path.size() >= 32768) return {};   // longer than any Windows path can be
        path.resize(path.size() * 2);          // truncated: grow the buffer and ask again
    }
    return parent_directory(path);
}

std::wstring parent_directory(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

std::wstring join_path(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (is_separator(a.back())) return a + b;
    return a + L"\\" + b;
}

std::wstring bias_file(const std::wstring& install_dir, std::wstring_view name) {
    return join_path(join_path(install_dir, L"bias"), std::wstring(name) + L".json");
}

std::wstring local_app_data_dir() {
    PWSTR known = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &known)) && known) dir = known;
    CoTaskMemFree(known);   // freed whether or not the call succeeded
    if (!dir.empty()) return dir;
    wchar_t temp[MAX_PATH + 1];
    const DWORD n = GetTempPathW(MAX_PATH + 1, temp);
    if (n == 0 || n > MAX_PATH) return {};
    dir.assign(temp, n);
    while (dir.size() > 3 && is_separator(dir.back())) dir.pop_back();   // keep "C:\" whole
    return dir;
}

std::wstring log_dir() { return join_path(join_path(local_app_data_dir(), L"Kokoro TTS"), L"logs"); }

bool ensure_directory(const std::wstring& dir) {
    if (dir.empty()) return false;
    if (directory_exists(dir)) return true;
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);   // creates missing parents; ERROR_ALREADY_EXISTS is fine
    return directory_exists(dir);
}

bool file_exists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool directory_exists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::string path_for_ansi_api(const std::wstring& path) {
    bool lossy = false;
    std::string ansi = to_acp(path, lossy);
    if (!lossy) return ansi;
    std::wstring short_path(MAX_PATH * 2, L'\0');
    const DWORD n = GetShortPathNameW(path.c_str(), short_path.data(), static_cast<DWORD>(short_path.size()));
    if (n > 0 && n < short_path.size()) {
        short_path.resize(n);
        bool short_lossy = false;
        std::string s = to_acp(short_path, short_lossy);
        if (!short_lossy) return s;
    }
    return ansi;   // lossy: the char API will not find the file; the caller logs it
}

std::wstring current_user_sid() {
    static const std::wstring sid = read_user_sid();   // a process's user never changes
    return sid;
}

std::wstring host_pipe_name() {
    const std::wstring sid = current_user_sid();
    if (sid.empty()) return {};
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) session = 0;
    return L"\\\\.\\pipe\\" + std::wstring(kPipePrefix) + std::to_wstring(session) + L"." + sid;
}

} // namespace kokoro_sapi
