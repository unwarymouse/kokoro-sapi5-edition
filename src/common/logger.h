#pragma once
#include <atomic>
#include <mutex>
#include <string>

namespace kokoro_sapi {
// Append-only UTF-8 log with timestamps; when the file passes 1 MB it is renamed to <name>.1 (replacing an
// older .1) and a new file starts. Thread-safe. Disabled (no-op) until open() succeeds.
class Logger {
public:
    bool open(const std::wstring& path);   // creates parent folders
    void log(const char* fmt, ...);        // printf-style, one line, '\n' appended
    bool enabled() const;
private:
    std::mutex mutex_;                     // guards path_ and every file operation
    std::wstring path_;
    std::atomic<bool> enabled_{false};
};
Logger& global_log();                       // process-wide instance
}
