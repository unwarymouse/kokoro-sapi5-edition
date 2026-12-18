#pragma once
#include <windows.h>
#include <optional>

// The settings window's dark theme (spec 3.3a): every dialog of KokoroVoiceSettings.exe follows the Windows app mode,
// dark when "Choose your app mode" is Dark, light otherwise, and never dark while a High Contrast theme is on or on a
// Windows 10 older than 1809. The controls stay the standard controls they are (same window class, text, state and
// keyboard handling), so names, roles, values and keys are those of the light window. What Windows 10 draws dark itself
// gets its dark class (SetWindowTheme: push buttons, scroll bars, edit borders, combo boxes, list headers) and the
// colour messages (WM_CTLCOLOR*, the list views' and progress bars' colours); what it has no dark look for is painted
// here: check boxes, trackbars and list rows through NM_CUSTOMDRAW, and group boxes, the tab strip, spin buttons,
// disabled labels, multi-line edit borders and the pages' backgrounds through a window subclass (theme.cpp says why).
namespace kokoro_sapi::settings::theme {

enum class Mode { Auto, Light, Dark };

struct Palette {
    COLORREF window = RGB(0x20, 0x20, 0x20);
    COLORREF control = RGB(0x2B, 0x2B, 0x2B);
    COLORREF border = RGB(0x3C, 0x3C, 0x3C);
    COLORREF text = RGB(0xF0, 0xF0, 0xF0);
    COLORREF disabled_text = RGB(0x9A, 0x9A, 0x9A);
    COLORREF selection = RGB(0x0A, 0x5B, 0xBF);
    COLORREF selection_text = RGB(0xFF, 0xFF, 0xFF);
    COLORREF slider_channel = RGB(0x3C, 0x3C, 0x3C);
    COLORREF slider_thumb = RGB(0xC8, 0xC8, 0xC8);
};

// Pure decision (unit-tested): apps_use_light_theme = the registry DWORD (nullopt when absent),
// high_contrast = SPI_GETHIGHCONTRAST flag. Dark only when mode is Dark, or Auto with the value 0 and no high contrast;
// high contrast always wins (light).
bool should_use_dark(Mode mode, std::optional<unsigned long> apps_use_light_theme, bool high_contrast);
// Whether a Windows build has the DarkMode_Explorer, DarkMode_CFD and DarkMode_ItemsView classes the dark theme paints
// with: Windows 10 1809 (build 17763) and later; 0, an unknown build, has not. Without them the window stays light.
bool dark_classes_available(unsigned long build);
bool read_apps_use_light_theme(std::optional<unsigned long>& value);   // HKCU\...\Themes\Personalize; false when absent
bool high_contrast_active();

void init(Mode mode);                 // once per process before the first dialog: stores the mode, calls SetPreferredAppMode when available
bool dark_active();                   // the current decision (re-evaluated by refresh())
void refresh();                       // re-evaluates the decision (on_setting_change and on_syscolor_change do, then apply what changed)
const Palette& palette();

// Paints a dialog and all its descendants with the decision (idempotent; called once a dialog's controls exist): the
// title bar, AllowDarkModeForWindow, the dark classes, the colours of list views and progress bars, the tab strip's
// owner-drawn items (TCS_OWNERDRAWFIXED, dark mode only) and the painting subclass. A dialog never painted dark is left
// alone in light mode; one that was gets the light defaults back. What it painted is recorded on the dialog.
void apply(HWND dialog);
unsigned apply_count();   // how many times apply() has painted a dialog (the self-test checks nothing is repainted needlessly)

// Message helpers for dialog procedures. Each returns true and sets *result when it handled the message
// (dark mode only); otherwise returns false and the dialog proceeds as before.
bool on_ctlcolor(HWND dialog, UINT msg, WPARAM wparam, LPARAM lparam, INT_PTR* result);     // WM_CTLCOLORDLG/STATIC/BTN/EDIT/LISTBOX
bool on_notify(HWND dialog, LPARAM lparam, INT_PTR* result);                                 // NM_CUSTOMDRAW: trackbars, check boxes, list rows
bool on_drawitem(HWND dialog, LPARAM lparam);                                                // the tab strip's items
// For top-level dialogs. WM_SETTINGCHANGE ("ImmersiveColorSet": the app mode or the accent colour; High Contrast
// comes with another area): the decision again, applied when it differs from what the dialog was painted with; true
// when it applied. WM_SYSCOLORCHANGE (High Contrast switched on or off): passed on to every descendant control, as
// top-level windows owe the common controls, in every mode; then the same; a dialog that went light again also gives
// its list views the system window colour again.
bool on_setting_change(HWND dialog, LPARAM lparam);
void on_syscolor_change(HWND dialog);

} // namespace kokoro_sapi::settings::theme
