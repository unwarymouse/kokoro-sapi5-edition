#include "voice_store.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <string_view>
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

bool VoiceStore::read_added(const std::wstring& path, std::vector<float>& table, std::string& error) {
    constexpr size_t kMaxBytes = kVoiceFileBytes + 65536;   // the table and NumPy's headers
    const std::string name = "the voice file " + to_utf8(path);
    std::ifstream in(path, std::ios::binary);
    if (!in) { error = "cannot open " + name; return false; }
    std::vector<char> bytes(kMaxBytes + 1);
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<size_t>(in.gcount()));
    if (bytes.size() > kMaxBytes) { error = name + " is too large for a Kokoro voice"; return false; }
    if (bytes.size() != kVoiceFileBytes) {
        const std::string_view all(bytes.data(), bytes.size());
        size_t npy = 0;
        if (all.starts_with(std::string_view("PK\3\4", 4))) {   // .npz: a zip whose first entry is the array
            const auto u16 = [&](size_t at) { return static_cast<size_t>(static_cast<unsigned char>(all[at]) | static_cast<unsigned char>(all[at + 1]) << 8); };
            if (all.size() < 30) { error = name + " is cut short"; return false; }
            if (u16(8) != 0) { error = name + " is a compressed NumPy file; save it with numpy.savez"; return false; }
            npy = 30 + u16(26) + u16(28);
        }
        // "\x93NUMPY", version 1.0, the header's length (2 bytes), the header
        if (npy + 10 > all.size() || all.substr(npy, 7) != std::string_view("\x93NUMPY\x01", 7)) {
            error = name + " is no Kokoro voice (" + std::to_string(all.size()) + " bytes)";
            return false;
        }
        const size_t length = static_cast<unsigned char>(all[npy + 8]) | static_cast<size_t>(static_cast<unsigned char>(all[npy + 9])) << 8;
        const size_t data = npy + 10 + length;
        const std::string_view header = data <= all.size() ? all.substr(npy + 10, length) : std::string_view();
        const auto has = [&](std::string_view what) { return header.find(what) != std::string_view::npos; };
        if (!has("'<f4'") || !has("'fortran_order': False") || !(has("(510, 1, 256)") || has("(510, 256)")) ||
            all.size() - data < kVoiceFileBytes) {
            error = name + " does not hold 510 rows of 256 float32 numbers";
            return false;
        }
        bytes = std::vector<char>(bytes.begin() + static_cast<std::ptrdiff_t>(data),
                                  bytes.begin() + static_cast<std::ptrdiff_t>(data + kVoiceFileBytes));
    }
    std::vector<float> parsed;
    parse(bytes, parsed);
    if (!std::all_of(parsed.begin(), parsed.end(), [](float f) { return std::isfinite(f); })) {
        error = name + " holds values that are no numbers";
        return false;
    }
    table = std::move(parsed);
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
