#include "settings.h"
#include <algorithm>
#include "rate_map.h"
#include "synth_tuning.h"
#include "voice_catalogue.h"

namespace kokoro_sapi {

namespace {
constexpr wchar_t kSpeechVoicesKey[] = L"Software\\Microsoft\\Speech\\Voices";
constexpr wchar_t kDefaultTokenValue[] = L"DefaultTokenId";
constexpr wchar_t kKokoroTokenId[] = L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech\\Voices\\Tokens\\KokoroTTS";
constexpr wchar_t kPreviousDefaultValue[] = L"PreviousDefaultVoice";   // in kUserSettingsKey: a DefaultTokenId

struct RegKey {
    HKEY h = nullptr;
    RegKey() = default;
    RegKey(const RegKey&) = delete;
    RegKey& operator=(const RegKey&) = delete;
    ~RegKey() { if (h) RegCloseKey(h); }
};

std::optional<std::wstring> read_sz(HKEY key, const wchar_t* name) {
    for (int attempt = 0; attempt < 3; ++attempt) {   // the value may grow between the size query and the read
        DWORD bytes = 0;
        if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS) return std::nullopt;
        std::wstring s(bytes / sizeof(wchar_t) + 1, L'\0');
        DWORD size = static_cast<DWORD>(s.size() * sizeof(wchar_t));
        const LSTATUS st = RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, s.data(), &size);
        if (st == ERROR_MORE_DATA) continue;
        if (st != ERROR_SUCCESS) return std::nullopt;
        s.resize(size / sizeof(wchar_t));
        while (!s.empty() && s.back() == L'\0') s.pop_back();
        return s;
    }
    return std::nullopt;
}

std::optional<DWORD> read_dword(HKEY key, const wchar_t* name) {
    DWORD value = 0, size = sizeof(value);
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) return std::nullopt;
    return value;
}

bool write_sz(HKEY key, const wchar_t* name, const std::wstring& value) {
    return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                          static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

// True when the key a token id names ("HKEY_LOCAL_MACHINE\\SOFTWARE\\...") exists, in either registry view.
bool token_exists(const std::wstring& id) {
    const size_t slash = id.find(L'\\');
    if (slash == std::wstring::npos) return false;
    const std::wstring root = id.substr(0, slash);
    const HKEY hive = root == L"HKEY_LOCAL_MACHINE" ? HKEY_LOCAL_MACHINE : root == L"HKEY_CURRENT_USER" ? HKEY_CURRENT_USER : nullptr;
    if (!hive) return false;
    for (const REGSAM view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
        RegKey key;
        if (RegOpenKeyExW(hive, id.c_str() + slash + 1, 0, KEY_QUERY_VALUE | view, &key.h) == ERROR_SUCCESS) return true;
    }
    return false;
}

bool write_dword(HKEY key, const wchar_t* name, DWORD value) {
    return RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS;
}

} // namespace

UserSettings load_user_settings(const wchar_t* subkey, HKEY root) {
    UserSettings s;
    RegKey key;
    if (!subkey || RegOpenKeyExW(root, subkey, 0, KEY_QUERY_VALUE, &key.h) != ERROR_SUCCESS) return s;
    if (auto v = read_sz(key.h, L"ActiveVoice")) s.active_voice = *v;
    if (auto v = read_dword(key.h, L"Speed")) s.speed = clamp_speed(static_cast<int>(*v));   // the DWORD bit pattern of the int
    if (auto v = read_dword(key.h, L"SentencePauseMs")) s.sentence_pause_ms = std::clamp(static_cast<int>(*v), 0, 5000);
    if (auto v = read_dword(key.h, L"Debug")) s.debug = *v != 0;
    if (auto v = read_dword(key.h, L"VolumeBoost")) s.volume_boost = std::clamp(static_cast<int>(*v), 0, 200);
    if (auto v = read_dword(key.h, L"Threads")) s.threads = *v <= kMaxSynthThreads ? static_cast<int>(*v) : 0;
    if (auto v = read_dword(key.h, L"QuickStart")) s.quick_start = *v <= 2 ? static_cast<int>(*v) : 1;
    return s;
}

bool save_user_settings(const UserSettings& s, const wchar_t* subkey, HKEY root) {
    RegKey key;
    if (!subkey || RegCreateKeyExW(root, subkey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key.h, nullptr) != ERROR_SUCCESS)
        return false;
    return write_sz(key.h, L"ActiveVoice", s.active_voice)
        && write_dword(key.h, L"Speed", static_cast<DWORD>(s.speed))
        && write_dword(key.h, L"SentencePauseMs", static_cast<DWORD>(s.sentence_pause_ms))
        && write_dword(key.h, L"Debug", s.debug ? 1u : 0u)
        && write_dword(key.h, L"VolumeBoost", static_cast<DWORD>(s.volume_boost))
        && write_dword(key.h, L"QuickStart", static_cast<DWORD>(s.quick_start));
}

bool delete_user_settings(const wchar_t* subkey, HKEY root) {
    if (!subkey || !*subkey) return false;   // RegDeleteTreeW with no subkey would empty the whole root
    const LSTATUS st = RegDeleteTreeW(root, subkey);
    return st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND;
}

std::optional<MachineSettings> load_machine_settings(HKEY root, const wchar_t* token_subkey) {
    RegKey key;
    if (!token_subkey || RegOpenKeyExW(root, token_subkey, 0, KEY_READ | KEY_WOW64_64KEY, &key.h) != ERROR_SUCCESS)
        return std::nullopt;
    auto install_dir = read_sz(key.h, L"InstallDir");
    if (!install_dir || install_dir->empty()) return std::nullopt;
    MachineSettings m;
    m.install_dir = std::move(*install_dir);
    m.default_voice = read_sz(key.h, L"DefaultVoice").value_or(L"");
    if (m.default_voice.empty()) m.default_voice = kDefaultVoiceId;   // the engine falls back the same way
    return m;
}

bool default_voice_is_kokoro() {
    RegKey key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kSpeechVoicesKey, 0, KEY_QUERY_VALUE, &key.h) != ERROR_SUCCESS) return false;
    const auto id = read_sz(key.h, kDefaultTokenValue);
    return id && CompareStringOrdinal(id->c_str(), -1, kKokoroTokenId, -1, TRUE) == CSTR_EQUAL;
}

bool set_default_voice_to_kokoro(bool enable) {
    if (enable) {
        if (default_voice_is_kokoro()) return true;   // and what was the default before it stays remembered
        RegKey key;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kSpeechVoicesKey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key.h, nullptr) != ERROR_SUCCESS)
            return false;
        RegKey own;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kUserSettingsKey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &own.h, nullptr) == ERROR_SUCCESS)
            write_sz(own.h, kPreviousDefaultValue, read_sz(key.h, kDefaultTokenValue).value_or(L""));
        return write_sz(key.h, kDefaultTokenValue, kKokoroTokenId);
    }
    if (!default_voice_is_kokoro()) return true;   // another voice (or none) is the default: leave it alone
    {
        RegKey own, key;
        std::wstring previous;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kUserSettingsKey, 0, KEY_QUERY_VALUE, &own.h) == ERROR_SUCCESS)
            previous = read_sz(own.h, kPreviousDefaultValue).value_or(L"");
        if (token_exists(previous) && RegOpenKeyExW(HKEY_CURRENT_USER, kSpeechVoicesKey, 0, KEY_SET_VALUE, &key.h) == ERROR_SUCCESS)
            return write_sz(key.h, kDefaultTokenValue, previous);
    }
    const LSTATUS st = RegDeleteKeyValueW(HKEY_CURRENT_USER, kSpeechVoicesKey, kDefaultTokenValue);
    return st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND;
}

bool default_voice_is_set() {
    RegKey key;
    return RegOpenKeyExW(HKEY_CURRENT_USER, kSpeechVoicesKey, 0, KEY_QUERY_VALUE, &key.h) == ERROR_SUCCESS &&
           read_sz(key.h, kDefaultTokenValue).has_value();
}

} // namespace kokoro_sapi
