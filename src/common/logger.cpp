#include "logger.h"
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <locale.h>
#include <vector>
#include "paths.h"

namespace kokoro_sapi {

namespace {
constexpr LONGLONG kRotateBytes = 1024 * 1024;

// printf converts %ls arguments through the formatting locale. The default "C" locale fails on anything
// outside ASCII, so the log formats with a UTF-8 locale (UCRT, Windows 10 1803 and later). LC_CTYPE alone: with LC_ALL
// the user's regional format would come too, and write "rtf 0,304" where it has a decimal comma.
struct Utf8Locale {
    _locale_t locale = _create_locale(LC_CTYPE, ".UTF-8");
    ~Utf8Locale() { if (locale) _free_locale(locale); }
};

std::string format_message(const char* fmt, va_list args) {
    static const Utf8Locale utf8;
    va_list probe;
    va_copy(probe, args);
    const int n = utf8.locale ? _vscprintf_l(fmt, utf8.locale, probe) : _vscprintf(fmt, probe);
    va_end(probe);
    if (n < 0) return std::string("(log line could not be formatted) ") + fmt;
    std::string text(static_cast<size_t>(n), '\0');
    if (n > 0) {
        if (utf8.locale) _vsnprintf_s_l(text.data(), text.size() + 1, _TRUNCATE, fmt, utf8.locale, args);
        else std::vsnprintf(text.data(), text.size() + 1, fmt, args);
    }
    return text;
}

constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

// FILE_SHARE_DELETE: another process may rotate the file meanwhile (a line then ends up in .1), and this open does not
// fail while it does.
HANDLE open_for_append(const std::wstring& path) {
    return CreateFileW(path.c_str(), FILE_APPEND_DATA, kShareAll, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

bool is_full(HANDLE file) {
    LARGE_INTEGER size{};
    return GetFileSizeEx(file, &size) && size.QuadPart >= kRotateBytes;
}

// Renames a full log to <path>.1. Several processes write sapi.log and may find it full together: the size is checked
// again on the very handle that is renamed, so the new file the first of them started is never renamed over the .1 that
// it has just made. A failure (a program holds one of the two files) leaves the log to grow until the next line.
void rotate(const std::wstring& path) {
    const HANDLE file = CreateFileW(path.c_str(), DELETE | FILE_READ_ATTRIBUTES, kShareAll, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    if (is_full(file)) {
        const std::wstring old = path + L".1";
        const size_t name_bytes = old.size() * sizeof(wchar_t);
        std::vector<BYTE> buffer(sizeof(FILE_RENAME_INFO) + name_bytes);   // with room for the terminator
        auto* const info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
        info->ReplaceIfExists = TRUE;
        info->FileNameLength = static_cast<DWORD>(name_bytes);
        std::memcpy(info->FileName, old.c_str(), name_bytes);
        SetFileInformationByHandle(file, FileRenameInfo, info, static_cast<DWORD>(buffer.size()));
    }
    CloseHandle(file);
}
} // namespace

bool Logger::open(const std::wstring& path) {
    if (path.empty()) return false;
    const std::wstring dir = parent_directory(path);
    if (!dir.empty() && !ensure_directory(dir)) return false;
    const HANDLE file = open_for_append(path);
    if (file == INVALID_HANDLE_VALUE) return false;
    CloseHandle(file);
    std::lock_guard lock(mutex_);
    path_ = path;
    enabled_ = true;
    return true;
}

void Logger::log(const char* fmt, ...) {
    if (!enabled_ || !fmt) return;
    va_list args;
    va_start(args, fmt);
    std::string message = format_message(fmt, args);
    va_end(args);
    for (char& c : message) if (c == '\r' || c == '\n') c = ' ';   // one entry, one line
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char stamp[64];
    std::snprintf(stamp, sizeof stamp, "%04u-%02u-%02u %02u:%02u:%02u.%03u [%lu:%lu] ",
                  static_cast<unsigned>(t.wYear), static_cast<unsigned>(t.wMonth), static_cast<unsigned>(t.wDay),
                  static_cast<unsigned>(t.wHour), static_cast<unsigned>(t.wMinute), static_cast<unsigned>(t.wSecond),
                  static_cast<unsigned>(t.wMilliseconds), GetCurrentProcessId(), GetCurrentThreadId());
    const std::string line = stamp + message + "\n";

    std::lock_guard lock(mutex_);
    HANDLE file = open_for_append(path_);
    if (file == INVALID_HANDLE_VALUE) return;
    if (is_full(file)) {
        CloseHandle(file);
        rotate(path_);
        file = open_for_append(path_);
        if (file == INVALID_HANDLE_VALUE) return;
    }
    DWORD written = 0;
    WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    CloseHandle(file);
}

bool Logger::enabled() const { return enabled_; }

Logger& global_log() {
    static Logger log;
    return log;
}

} // namespace kokoro_sapi
