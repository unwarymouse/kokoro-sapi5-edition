#pragma once
#include <windows.h>
#include <string>
#include "settings.h"

namespace kokoro_sapi::settings {

// What the settings window works on. main.cpp fills it from the voice token (load_machine_settings) and the command
// line; --install-dir, --model-dir, --settings-key and --lexicon are dev and self-test overrides.
struct DialogContext {
    std::wstring install_dir;
    std::wstring model_dir;                           // model_dir_of(install_dir) unless --model-dir: voices.json is here
    std::wstring settings_key = kUserSettingsKey;
    std::wstring default_voice = kDefaultVoiceId;   // the token's DefaultVoice: what an empty ActiveVoice stands for
    std::wstring lexicon_path;                        // the speech text rules file (lexicon_path() unless --lexicon)
    HWND parent = nullptr;                            // owner window (--parent from DisplayUI), or none
    bool selftest = false;
    // The voice check: when the window opens and before each Speak, the catalogue is looked at and then the host is
    // connected to (started when none runs). The self-test's own window turns it off: it starts no host.
    bool check_voice = true;
    // Self-test only: every host a window starts (the voice check, Test voice) listens on this pipe name instead of the
    // user's own (the host's --pipe) and exits after test_idle_seconds idle: a host of the self-test's own, never the
    // installed voice's (which the engine, NVDA included, is using meanwhile).
    std::wstring test_pipe;
    int test_idle_seconds = 0;
};

// IDD_MAIN's dialog procedure. WM_INITDIALOG's lParam is a const DialogContext*, copied by the dialog.
INT_PTR CALLBACK MainDialogProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

// --selftest (build.py test): the dialog, hidden, driven through its controls and model functions. It writes only
// ctx.settings_key and ctx.lexicon_path and deletes both at the end; it never shows a window or a message box.
// 0 = passed, 1 = failed, 2 = refused: ctx names the user's own settings key (or a key above it) or speech text rules
// file, which the self-test would delete. Each check is reported through OutputDebugStringW and stderr or the
// parent's console.
int run_selftest(HINSTANCE instance, const DialogContext& ctx);

// Helpers the pages share.
// Enables or disables a control. A control that is disabled while it has the focus first hands the focus on to the
// next control in the Tab order, so a keyboard or screen reader user is never left on a dead control.
void enable_control(HWND control, bool enable);
// The accessible name of a control that has no static label before it (Dynamic Annotation of PROPID_ACC_NAME).
void set_accessible_name(HWND control, const wchar_t* name);
// The accessible value a screen reader reads for a control (Dynamic Annotation of PROPID_ACC_VALUE).
void set_accessible_value(HWND control, const wchar_t* value);
// A polite live region (UI Automation's LiveSetting, set through Dynamic Annotation): screen readers that follow live
// regions announce the control's text whenever NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED) is raised for it.
void make_live_region(HWND control);
// A report-view column `width` pixels wide at 96 DPI, scaled to the list's DPI.
void add_list_column(HWND list, int index, const wchar_t* title, int width);
std::wstring window_text(HWND window);

} // namespace kokoro_sapi::settings
