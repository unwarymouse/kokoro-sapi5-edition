#pragma once
#include <windows.h>
#include <string>
#include <string_view>

namespace kokoro_sapi {
std::wstring module_directory(HMODULE module);   // folder containing the module, no trailing backslash
std::wstring parent_directory(const std::wstring& path);
std::wstring join_path(const std::wstring& a, const std::wstring& b);
// A normalization bias dictionary (spec 3.4a, bias.h): <install_dir>\bias\<name>.json.
std::wstring bias_file(const std::wstring& install_dir, std::wstring_view name);
std::wstring local_app_data_dir();               // %LOCALAPPDATA%, or %TEMP% if unset
// %LOCALAPPDATA%\Kokoro TTS\logs: the engine's sapi.log and the host's host.log.
std::wstring log_dir();
bool ensure_directory(const std::wstring& dir);  // creates missing parents; true if it exists afterwards
bool file_exists(const std::wstring& path);
bool directory_exists(const std::wstring& path);
// What a char-path API (espeak-ng's espeak_Initialize) can open: those paths go through the ANSI code page. Returns
// the path encoded in CP_ACP when every character survives, else the 8.3 short form (needs the file to exist), else
// the lossy CP_ACP form.
std::string path_for_ansi_api(const std::wstring& path);
// The string form of this process's user SID (its token's TokenUser, "S-1-5-21-..."), read once; empty when it
// cannot be read.
std::wstring current_user_sid();
// The host's pipe: \\.\pipe\KokoroTTS.SAPI.<session-id>.<user-sid>. One host per user and session serves every voice
// (each SYNTH names its voice). Each account has its own host: the one SYSTEM starts (NVDA on the secure desktop) or
// another user's never answers for this one (research 01, section 4.9). Empty when this process's user SID cannot be
// read: no name is shared by every account whose SID is unreadable (the host then exits 3, a client fails with
// "cannot determine the current user").
std::wstring host_pipe_name();
constexpr wchar_t kPipePrefix[] = L"KokoroTTS.SAPI.";   // what every host pipe's name starts with, in the pipe folder
}
