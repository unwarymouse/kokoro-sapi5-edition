#pragma once
#include <windows.h>
#include <optional>
#include <string>
#include "voice_catalogue.h"   // kDefaultVoiceId

namespace kokoro_sapi {

constexpr wchar_t kUserSettingsKey[] = L"Software\\Kokoro TTS\\SAPI";
constexpr wchar_t kTokenKey[] = L"SOFTWARE\\Microsoft\\Speech\\Voices\\Tokens\\KokoroTTS";

struct UserSettings {
    std::wstring active_voice;          // a catalogue voice id ("af_heart"); empty = the token's DefaultVoice
    int speed = 0;                      // -20..20, steps of 0.1x (rate_map.h speed_factor)
    int sentence_pause_ms = 200;
    bool debug = false;
    int volume_boost = 100;             // percent, 0..200: multiplies the engine's gain (spec 3.4a)
    // Threads: 0 = automatic, else 1..64; hidden, read by the voice host when it starts (spec 3.4b). A value the
    // product never writes: save_user_settings leaves it as the user stored it.
    int threads = 0;
    // QuickStart (text_split.h QuickStartCut): 0 off (a Speak's first sentence whole), 1 balanced, 2 fastest; another
    // value counts as balanced. Stored by the settings window.
    int quick_start = 1;
    bool operator==(const UserSettings&) const = default;
};

// Never fails: a missing key or value yields the defaults above. Out-of-range values are clamped
// (speed to -20..20, sentence_pause_ms to 0..5000, volume_boost to 0..200, threads to 0 when over 64, quick_start
// to 1 when over 2).
UserSettings load_user_settings(const wchar_t* subkey = kUserSettingsKey, HKEY root = HKEY_CURRENT_USER);
bool save_user_settings(const UserSettings& s, const wchar_t* subkey = kUserSettingsKey, HKEY root = HKEY_CURRENT_USER);
bool delete_user_settings(const wchar_t* subkey, HKEY root = HKEY_CURRENT_USER);

// Values the installer writes into the voice token (64-bit view). The engine reads them through the
// SAPI token object instead; the settings program and tests read them here. The model and the voice catalogue are in
// model_dir_of(install_dir).
struct MachineSettings { std::wstring install_dir, default_voice; };
std::optional<MachineSettings> load_machine_settings(HKEY root = HKEY_LOCAL_MACHINE, const wchar_t* token_subkey = kTokenKey);

// HKCU\Software\Microsoft\Speech\Voices\DefaultTokenId (not WOW64-redirected, one write serves both).
bool default_voice_is_kokoro();
// True remembers the default it replaces (PreviousDefaultVoice in kUserSettingsKey). False, while KokoroTTS is the
// default, puts that one back when its token still exists; else it deletes the value, and SAPI then chooses a voice
// itself, which may well be KokoroTTS.
bool set_default_voice_to_kokoro(bool enable);
bool default_voice_is_set();   // any DefaultTokenId at all

} // namespace kokoro_sapi
