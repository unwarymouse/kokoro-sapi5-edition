#include "voice_store.h"
#include <windows.h>
#include <cstring>
#include <cwctype>
#include "paths.h"
#include "tokenizer.h"
#include "utf.h"

namespace kokoro_sapi::host {

namespace {
// The whole file, when it is exactly `expected` bytes long (anything else is no voice file).
bool read_exact(const std::wstring& path, size_t expected, std::vector<char>& out, std::string& error) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = "cannot open the voice file " + to_utf8(path) + " (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) != FALSE;
    if (!ok || static_cast<unsigned long long>(size.QuadPart) != expected) {
        error = "the voice file " + to_utf8(path) + " is " + std::to_string(size.QuadPart) + " bytes, not " +
                std::to_string(expected);
        CloseHandle(h);
        return false;
    }
    out.resize(expected);
    DWORD n = 0;
    ok = ReadFile(h, out.data(), static_cast<DWORD>(expected), &n, nullptr) && n == expected;
    CloseHandle(h);
    if (!ok) error = "cannot read the voice file " + to_utf8(path);
    return ok;
}
} // namespace

bool VoiceStore::parse(const std::vector<char>& bytes, std::vector<float>& table) {
    if (bytes.size() != kVoiceFileBytes) return false;
    table.resize(kStyleTableRows * kStyleDim);
    std::memcpy(table.data(), bytes.data(), bytes.size());   // little-endian float32, as Windows has them
    return true;
}

const float* VoiceStore::style(const std::wstring& id, size_t tokens, std::string& error) {
    std::wstring key = id;
    for (wchar_t& c : key) c = static_cast<wchar_t>(std::towlower(c));
    auto it = table_.find(key);
    if (it == table_.end()) {
        std::vector<char> bytes;
        if (!read_exact(join_path(dir_, key + L".bin"), kVoiceFileBytes, bytes, error)) return nullptr;
        std::vector<float> table;
        parse(bytes, table);
        it = table_.emplace(key, std::move(table)).first;
    }
    return it->second.data() + style_row(tokens) * kStyleDim;
}

} // namespace kokoro_sapi::host
