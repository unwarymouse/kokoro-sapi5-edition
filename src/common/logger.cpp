#include "logger.h"
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <locale.h>
#include "paths.h"

namespace kokoro_sapi {

namespace {
constexpr LONGLONG kRotateBytes = 1024 * 1024;

// printf converts %ls arguments through the formatting locale. The default "C" locale fails on anything
// outside ASCII, so the log formats with a UTF-8 locale (UCRT, Windows 10 1803 and later).
struct Utf8Locale {
    _locale_t locale = _create_locale(LC_ALL, ".UTF-8");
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

HANDLE open_for_append(const std::wstring& path) {
    return CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, nullptr);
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
    LARGE_INTEGER size{};
    if (GetFileSizeEx(file, &size) && size.QuadPart >= kRotateBytes) {
        CloseHandle(file);
        MoveFileExW(path_.c_str(), (path_ + L".1").c_str(), MOVEFILE_REPLACE_EXISTING);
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
