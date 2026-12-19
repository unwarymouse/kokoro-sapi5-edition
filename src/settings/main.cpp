// KokoroVoiceSettings.exe: the Kokoro TTS settings window (spec 3.3). The Speech control panel's Settings... button
// starts it through the engine's DisplayUI (--parent), the Start menu without arguments, build.py with --selftest.
//   [--parent <hwnd>] [--install-dir <dir>] [--model-dir <dir>] [--settings-key <HKCU subkey>] [--lexicon <path>]
//   [--theme light|dark|auto] [--selftest] [--screenshot <dir>] [--set-default]
//   [--install-voice <folder> --voice-hashes <sha256,sha256,sha256>] [--remove-voice <id>]   (started by the window itself, elevated: added_voices.h)
#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <cstdint>
#include <cwchar>
#include <string>
#include "added_voices.h"
#include "lexicon.h"
#include "main_dialog.h"
#include "paths.h"
#include "resource.h"
#include "settings.h"
#include "screenshot.h"
#include "theme.h"
#include "voice_catalogue.h"

using namespace kokoro_sapi;
using namespace kokoro_sapi::settings;

namespace {
constexpr wchar_t kSelfTestKey[] = L"Software\\Kokoro TTS Test\\SAPI";

struct Options {
    DialogContext ctx;
    bool set_default = false;
    std::wstring install_voice, voice_hashes, remove_voice;   // the elevated part of Add voice and Remove voice
    theme::Mode theme = theme::Mode::Auto;   // --theme: auto follows the Windows app mode (spec 3.3a)
    std::wstring theme_name = L"auto";        // as given, for --screenshot's file names
    std::wstring screenshot_dir;              // --screenshot <dir>
};

// --theme light|dark|auto, in any case; anything else is auto.
theme::Mode theme_mode(const wchar_t* value) {
    const auto is = [value](const wchar_t* name) { return CompareStringOrdinal(value, -1, name, -1, TRUE) == CSTR_EQUAL; };
    return is(L"dark") ? theme::Mode::Dark : is(L"light") ? theme::Mode::Light : theme::Mode::Auto;
}

std::wstring temp_dir() {
    wchar_t buffer[MAX_PATH + 1];
    const DWORD n = GetTempPathW(MAX_PATH + 1, buffer);
    std::wstring dir(buffer, n > 0 && n <= MAX_PATH ? n : 0);
    while (dir.size() > 3 && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
    return dir;
}

Options parse_command_line() {
    Options o;
    // Where things are: the voice token the installer wrote; without one (a dev run), the folder above bin.
    const std::wstring root = parent_directory(module_directory(nullptr));
    if (const auto machine = load_machine_settings()) {
        o.ctx.install_dir = machine->install_dir;
        o.ctx.default_voice = machine->default_voice;
    } else {
        o.ctx.install_dir = root;
    }
    bool model_given = false, key_given = false, lexicon_given = false, theme_given = false;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i) {
        const std::wstring option = argv[i];
        const bool has_value = i + 1 < argc;
        if (option == L"--selftest") {
            o.ctx.selftest = true;
        } else if (option == L"--screenshot" && has_value) {   // the self-test's settings and rules, so never the user's
            o.screenshot_dir = argv[++i];
            o.ctx.selftest = true;
        } else if (option == L"--set-default") {
            o.set_default = true;
        } else if (option == L"--install-voice" && has_value) {
            o.install_voice = argv[++i];
        } else if (option == L"--voice-hashes" && has_value) {
            o.voice_hashes = argv[++i];
        } else if (option == L"--remove-voice" && has_value) {
            o.remove_voice = argv[++i];
        } else if (option == L"--parent" && has_value) {
            const auto handle = reinterpret_cast<HWND>(static_cast<uintptr_t>(std::wcstoull(argv[++i], nullptr, 0)));
            o.ctx.parent = handle && IsWindow(handle) ? handle : nullptr;
        } else if (option == L"--model-dir" && has_value) {
            o.ctx.model_dir = argv[++i];
            model_given = true;
        } else if (option == L"--install-dir" && has_value) {
            o.ctx.install_dir = argv[++i];
        } else if (option == L"--settings-key" && has_value) {
            o.ctx.settings_key = argv[++i];
            key_given = true;
        } else if (option == L"--lexicon" && has_value) {
            o.ctx.lexicon_path = argv[++i];
            lexicon_given = true;
        } else if (option == L"--theme" && has_value) {
            o.theme = theme_mode(argv[++i]);
            theme_given = true;
            o.theme_name = argv[i];
        }   // anything else is ignored: the window opens all the same
    }
    LocalFree(argv);
    if (!model_given) o.ctx.model_dir = model_dir_of(o.ctx.install_dir);   // as the engine
    if (!lexicon_given) o.ctx.lexicon_path = lexicon_path();
    if (o.ctx.selftest) {   // the self-test never touches the user's own settings or speech text rules
        if (!key_given) o.ctx.settings_key = kSelfTestKey;
        if (!lexicon_given) o.ctx.lexicon_path = join_path(temp_dir(), L"kokoro_sapi_tests\\settings_selftest\\lexicon.json");
        if (!theme_given && o.screenshot_dir.empty()) o.theme = theme::Mode::Dark;   // the dialogs are driven through their dark painting
    }
    return o;
}
} // namespace

int WINAPI wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    INITCOMMONCONTROLSEX controls{};
    controls.dwSize = sizeof controls;
    controls.dwICC = ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_UPDOWN_CLASS | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES | ICC_TAB_CLASSES;
    InitCommonControlsEx(&controls);
    const Options o = parse_command_line();
    if (!o.install_voice.empty()) return static_cast<int>(install_voice(o.install_voice, o.voice_hashes, own_voices_dir()));
    if (!o.remove_voice.empty()) return static_cast<int>(remove_voice(o.remove_voice, own_voices_dir()));
    theme::init(o.theme);   // before the first dialog
    int rc = 0;
    if (o.set_default) {
        rc = set_default_voice_to_kokoro(true) ? 0 : 1;
    } else if (!o.screenshot_dir.empty()) {
        rc = save_screenshots(instance, o.ctx, o.screenshot_dir, o.theme_name);
    } else if (o.ctx.selftest) {
        rc = run_selftest(instance, o.ctx);
    } else if (DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), o.ctx.parent, MainDialogProc, reinterpret_cast<LPARAM>(&o.ctx)) == -1) {
        MessageBoxW(o.ctx.parent, L"The Kokoro TTS Voice Settings window could not be opened.", L"Kokoro TTS", MB_OK | MB_ICONERROR);
        rc = 1;
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return rc;
}
