// The settings window's dark theme (spec 3.3a): the decision (the Windows app mode, High Contrast, --theme), the
// palette, the uxtheme and DWM plumbing, and the painting every dialog procedure forwards its messages to. Light mode
// leaves a window as 1.0 drew it: a dialog never painted dark is not touched (WM_SYSCOLORCHANGE is only passed on to
// its controls, as every top-level window owes them), and one that was gets its defaults back.
//
// What Windows 10 offers in dark (checked on build 19045): DarkMode_Explorer push buttons, scroll bars and tooltips,
// DarkMode_CFD edit borders and drop-down combo boxes, DarkMode_ItemsView list headers (whose text colour still comes
// from the DC). There is no dark class for check boxes, group boxes, tabs, spin buttons, trackbars or progress bars,
// and a disabled static is drawn embossed on a dark background. Those are painted here instead, each control staying the
// standard control it is (same window class, text, state and keyboard handling, so screen readers read it as before):
// check boxes, trackbars, list items and headers through NM_CUSTOMDRAW, progress bars through their colour messages,
// and group boxes, the tab strip (owner-drawn items, TCS_OWNERDRAWFIXED in dark mode only), spin buttons, disabled
// labels, multi-line edit borders and the pages' backgrounds through a window subclass that paints them.
#include "theme.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>

namespace kokoro_sapi::settings::theme {

namespace {

// uxtheme's dark mode functions, exported by ordinal only (Windows 10 1903, build 18362, and later). Each is looked up
// once and may be missing; without them the window still paints dark through the messages, some chrome stays light.
enum class PreferredAppMode { Default = 0, AllowDark = 1, ForceDark = 2, ForceLight = 3 };
using SetPreferredAppModeFn = PreferredAppMode(WINAPI*)(PreferredAppMode);   // 135
using AllowDarkModeForWindowFn = bool(WINAPI*)(HWND, bool);                  // 133
using RefreshImmersiveColorPolicyStateFn = void(WINAPI*)();                   // 104
using FlushMenuThemesFn = void(WINAPI*)();                                    // 136
constexpr DWORD kDarkModeBuild = 18362;
constexpr DWORD kDarkClassesBuild = 17763;   // Windows 10 1809: DarkMode_Explorer, DarkMode_CFD, DarkMode_ItemsView
constexpr DWORD kDarkTitleBar = 20;          // DWMWA_USE_IMMERSIVE_DARK_MODE, build 19041 and later
constexpr DWORD kDarkTitleBarOld = 19;       // the same attribute before build 19041

constexpr wchar_t kPersonalizeKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
constexpr UINT_PTR kSubclassId = 0x50495045;   // the painting subclass (subclass_proc)

// What apply() last painted a dialog with, kept as a window property on it: dark, or light again after dark (its list
// views then hold a background colour apply() gave them, which on_syscolor_change sets again). No property: never
// painted dark, the 1.0 window. The property is named by a global atom added once, so setting it adds no reference to
// the atom each time and leaves nothing behind when the dialog is destroyed.
enum class Painted : uintptr_t { Never = 0, Dark = 1, Restored = 2 };
constexpr wchar_t kPaintedProp[] = L"KokoroTTS.Theme.Painted";

// The atom, added on first use and deleted at exit; 0 when the atom table refused it (the name is used then).
class PropertyAtom {
public:
    PropertyAtom() = default;
    PropertyAtom(const PropertyAtom&) = delete;
    PropertyAtom& operator=(const PropertyAtom&) = delete;
    ~PropertyAtom() {
        if (atom_) GlobalDeleteAtom(atom_);
    }
    const wchar_t* name() {
        if (!tried_) {
            tried_ = true;
            atom_ = GlobalAddAtomW(kPaintedProp);
        }
        return atom_ ? MAKEINTATOM(atom_) : kPaintedProp;
    }

private:
    ATOM atom_ = 0;
    bool tried_ = false;
};
PropertyAtom g_painted_prop;

Painted painted(HWND dialog) { return static_cast<Painted>(reinterpret_cast<uintptr_t>(GetPropW(dialog, g_painted_prop.name()))); }
void set_painted(HWND dialog, Painted state) {
    SetPropW(dialog, g_painted_prop.name(), reinterpret_cast<HANDLE>(static_cast<uintptr_t>(state)));
}

struct State {
    Mode mode = Mode::Auto;
    bool dark = false;
    bool resolved = false;   // the uxtheme functions were looked up
    SetPreferredAppModeFn set_preferred_app_mode = nullptr;
    AllowDarkModeForWindowFn allow_dark_mode_for_window = nullptr;
    RefreshImmersiveColorPolicyStateFn refresh_immersive_color_policy_state = nullptr;
    FlushMenuThemesFn flush_menu_themes = nullptr;
};
State g_state;
const Palette g_palette{};

// The two brushes the dialogs paint with, made on first use and deleted at exit.
struct Brushes {
    HBRUSH window = nullptr;
    HBRUSH control = nullptr;
    Brushes() = default;
    Brushes(const Brushes&) = delete;
    Brushes& operator=(const Brushes&) = delete;
    ~Brushes() {
        if (window) DeleteObject(window);
        if (control) DeleteObject(control);
    }
};
Brushes g_brushes;

HBRUSH window_brush() {
    if (!g_brushes.window) g_brushes.window = CreateSolidBrush(g_palette.window);
    return g_brushes.window;
}

HBRUSH control_brush() {
    if (!g_brushes.control) g_brushes.control = CreateSolidBrush(g_palette.control);
    return g_brushes.control;
}

// The Windows build number, from RtlGetVersion (GetVersionEx answers what the manifest declares); 0 when unknown.
DWORD windows_build() {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    static const DWORD build = [] {
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        const auto rtl_get_version = ntdll ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
        OSVERSIONINFOW info{};
        info.dwOSVersionInfoSize = sizeof info;
        return rtl_get_version && rtl_get_version(&info) == 0 && info.dwMajorVersion >= 10 ? info.dwBuildNumber : DWORD{0};
    }();
    return build;
}

void resolve() {
    if (g_state.resolved) return;
    g_state.resolved = true;
    if (windows_build() < kDarkModeBuild) return;
    const HMODULE uxtheme = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!uxtheme) return;
    g_state.set_preferred_app_mode = reinterpret_cast<SetPreferredAppModeFn>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(135)));
    g_state.allow_dark_mode_for_window = reinterpret_cast<AllowDarkModeForWindowFn>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(133)));
    g_state.refresh_immersive_color_policy_state =
        reinterpret_cast<RefreshImmersiveColorPolicyStateFn>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(104)));
    g_state.flush_menu_themes = reinterpret_cast<FlushMenuThemesFn>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(136)));
}

// The decision. Windows 10 before 1809 stays light: the app mode setting is there (1607 and later), but not the DarkMode
// classes, so the list headers and the combo boxes would fall back to light classes under the palette's light text.
bool evaluate() {
    if (!dark_classes_available(windows_build())) return false;
    std::optional<unsigned long> apps_use_light_theme;
    read_apps_use_light_theme(apps_use_light_theme);
    return should_use_dark(g_state.mode, apps_use_light_theme, high_contrast_active());
}

// The process's app mode, for what uxtheme draws itself (the system menu, scroll bars); the menus are flushed so they
// follow. Forced dark (--theme dark) also holds while Windows is light.
void set_app_mode() {
    resolve();
    if (!g_state.set_preferred_app_mode) return;
    g_state.set_preferred_app_mode(!g_state.dark                ? PreferredAppMode::Default
                                   : g_state.mode == Mode::Dark ? PreferredAppMode::ForceDark
                                                                : PreferredAppMode::AllowDark);
    if (g_state.refresh_immersive_color_policy_state) g_state.refresh_immersive_color_policy_state();
    if (g_state.flush_menu_themes) g_state.flush_menu_themes();
}

void allow_dark(HWND window, bool dark) {
    if (window && g_state.allow_dark_mode_for_window) g_state.allow_dark_mode_for_window(window, dark);
}

void set_title_bar(HWND window, bool dark) {
    const BOOL value = dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(window, kDarkTitleBar, &value, sizeof value)))
        DwmSetWindowAttribute(window, kDarkTitleBarOld, &value, sizeof value);
}

// Windows 10 paints a changed title bar colour only with the next activation change: the caption is drawn inactive and
// then as it was, which changes nothing else (no activation, no focus, no event for screen readers).
void repaint_title_bar(HWND window) {
    if (!IsWindowVisible(window)) return;
    const BOOL active = GetActiveWindow() == window ? TRUE : FALSE;
    DefWindowProcW(window, WM_NCACTIVATE, !active, 0);
    DefWindowProcW(window, WM_NCACTIVATE, active, 0);
}

enum class Kind {
    Other, Button, GroupBox, CheckBox, Static, Edit, ComboBox, ListView, Header, Trackbar, Progress, Tab, UpDown, ScrollBar, Dialog
};

Kind kind_of(HWND window) {
    wchar_t name[64] = {};
    if (!window || !GetClassNameW(window, name, static_cast<int>(std::size(name)))) return Kind::Other;
    const auto is = [&](const wchar_t* class_name) { return CompareStringOrdinal(name, -1, class_name, -1, TRUE) == CSTR_EQUAL; };
    if (is(WC_BUTTONW)) {
        switch (GetWindowLongPtrW(window, GWL_STYLE) & BS_TYPEMASK) {
            case BS_GROUPBOX: return Kind::GroupBox;
            case BS_CHECKBOX:
            case BS_AUTOCHECKBOX:
            case BS_3STATE:
            case BS_AUTO3STATE:
            case BS_RADIOBUTTON:
            case BS_AUTORADIOBUTTON: return (GetWindowLongPtrW(window, GWL_STYLE) & BS_PUSHLIKE) ? Kind::Button : Kind::CheckBox;
            default: return Kind::Button;
        }
    }
    if (is(WC_STATICW)) return Kind::Static;
    if (is(WC_EDITW)) return Kind::Edit;
    if (is(WC_COMBOBOXW)) return Kind::ComboBox;
    if (is(WC_LISTVIEWW)) return Kind::ListView;
    if (is(WC_HEADERW)) return Kind::Header;
    if (is(TRACKBAR_CLASSW)) return Kind::Trackbar;
    if (is(PROGRESS_CLASSW)) return Kind::Progress;
    if (is(WC_TABCONTROLW)) return Kind::Tab;
    if (is(UPDOWN_CLASSW)) return Kind::UpDown;
    if (is(WC_SCROLLBARW)) return Kind::ScrollBar;
    if (is(L"#32770")) return Kind::Dialog;
    return Kind::Other;
}

// ---- drawing helpers ----

int scaled(HWND window, int pixels) { return MulDiv(pixels, static_cast<int>(GetDpiForWindow(window)), 96); }

bool hides(HWND window, WORD cue) { return (SendMessageW(window, WM_QUERYUISTATE, 0, 0) & cue) != 0; }

std::wstring text_of(HWND window) {
    std::wstring text(static_cast<size_t>(std::max(0, GetWindowTextLengthW(window))) + 1, L'\0');
    text.resize(static_cast<size_t>(std::max(0, GetWindowTextW(window, text.data(), static_cast<int>(text.size())))));
    return text;
}

void fill(HDC dc, const RECT& rect, COLORREF color) {
    const COLORREF old = SetBkColor(dc, color);
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &rect, nullptr, 0, nullptr);
    SetBkColor(dc, old);
}

void frame(HDC dc, const RECT& rect, COLORREF color) {
    const RECT edges[] = {{rect.left, rect.top, rect.right, rect.top + 1}, {rect.left, rect.bottom - 1, rect.right, rect.bottom},
                          {rect.left, rect.top, rect.left + 1, rect.bottom}, {rect.right - 1, rect.top, rect.right, rect.bottom}};
    for (const RECT& edge : edges) fill(dc, edge, color);
}

// A filled shape in one colour (outline and inside); `shape` draws it with the selected pen and brush.
template <typename Shape>
void with_pen_and_brush(HDC dc, COLORREF color, int pen_width, Shape shape) {
    const HBRUSH brush = CreateSolidBrush(color);
    const HPEN pen = CreatePen(PS_SOLID, pen_width, color);
    const HGDIOBJ old_brush = SelectObject(dc, brush);
    const HGDIOBJ old_pen = SelectObject(dc, pen);
    shape();
    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(pen);
    DeleteObject(brush);
}

// The control's own font selected into `dc` for the lifetime of this object.
class FontScope {
public:
    FontScope(HDC dc, HWND control) : dc_(dc) {
        if (const auto font = reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0))) old_ = SelectObject(dc, font);
    }
    FontScope(const FontScope&) = delete;
    FontScope& operator=(const FontScope&) = delete;
    ~FontScope() {
        if (old_) SelectObject(dc_, old_);
    }

private:
    HDC dc_;
    HGDIOBJ old_ = nullptr;
};

// ---- custom draw (NM_CUSTOMDRAW, answered by the parent through on_notify) ----

// A trackbar in the palette: its channel and thumb; the tics and the focus rectangle stay the control's own.
LRESULT draw_trackbar(const NMCUSTOMDRAW& draw) {
    if (draw.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
    if (draw.dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
    if (draw.dwItemSpec == TBCD_CHANNEL) {
        fill(draw.hdc, draw.rc, g_palette.slider_channel);
        frame(draw.hdc, draw.rc, g_palette.border);
        return CDRF_SKIPDEFAULT;
    }
    if (draw.dwItemSpec == TBCD_THUMB) {
        const bool enabled = IsWindowEnabled(draw.hdr.hwndFrom) && !(draw.uItemState & CDIS_DISABLED);
        const RECT& r = draw.rc;
        const int radius = scaled(draw.hdr.hwndFrom, 2) * 2;
        with_pen_and_brush(draw.hdc, enabled ? g_palette.slider_thumb : g_palette.disabled_text, 1,
                           [&] { RoundRect(draw.hdc, r.left, r.top, r.right, r.bottom, radius, radius); });
        return CDRF_SKIPDEFAULT;
    }
    return CDRF_DODEFAULT;
}

// List rows: the selection in the palette (blue while the list has the focus, grey otherwise) instead of the system
// highlight, which turns light grey when the list loses the focus.
LRESULT draw_list(NMLVCUSTOMDRAW& draw) {
    if (draw.nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
    if (draw.nmcd.dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
    const HWND list = draw.nmcd.hdr.hwndFrom;
    const int row = static_cast<int>(draw.nmcd.dwItemSpec);
    if (ListView_GetItemState(list, row, LVIS_SELECTED) & LVIS_SELECTED) {
        const bool focused = GetFocus() == list;
        draw.clrText = focused ? g_palette.selection_text : g_palette.text;
        draw.clrTextBk = focused ? g_palette.selection : g_palette.border;
        draw.nmcd.uItemState &= ~CDIS_SELECTED;   // the colours above, not the system highlight
    }
    return CDRF_DODEFAULT;
}

// A check box (or radio button) drawn whole: the box in the palette and the label in the palette's text colour (the
// visual style would draw the label black). Under the mouse the box's edge is lighter (and an unchecked box's face);
// held down, an unchecked box's face is darker and a checked one's grey under its mark. The focus rectangle and the
// accelerator underline follow the UI state.
LRESULT draw_check_box(const NMCUSTOMDRAW& draw) {
    if (draw.dwDrawStage != CDDS_PREPAINT) return CDRF_DODEFAULT;
    const HWND button = draw.hdr.hwndFrom;
    const HDC dc = draw.hdc;
    const RECT client = draw.rc;
    const LONG_PTR style = GetWindowLongPtrW(button, GWL_STYLE);
    const LONG_PTR type = style & BS_TYPEMASK;
    const bool radio = type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON;
    const bool enabled = IsWindowEnabled(button) && !(draw.uItemState & CDIS_DISABLED);
    const bool pressed = (draw.uItemState & CDIS_SELECTED) != 0;
    const bool hot = (draw.uItemState & CDIS_HOT) != 0;
    const LRESULT check = SendMessageW(button, BM_GETCHECK, 0, 0);
    fill(dc, client, g_palette.window);

    const int size = scaled(button, 13);
    RECT box{client.left, client.top + (client.bottom - client.top - size) / 2, 0, 0};
    box.right = box.left + size;
    box.bottom = box.top + size;
    const COLORREF ink = enabled ? g_palette.text : g_palette.disabled_text;
    const bool on = check != BST_UNCHECKED;
    COLORREF face = g_palette.window, edge = ink;   // disabled
    if (enabled && pressed) {
        face = on ? g_palette.border : g_palette.window;
        edge = on ? g_palette.selection : ink;
    } else if (enabled) {
        face = on ? g_palette.selection : hot ? g_palette.border : g_palette.control;
        edge = hot ? g_palette.selection_text : on ? g_palette.selection : ink;
    }
    if (radio) {
        with_pen_and_brush(dc, edge, 1, [&] { Ellipse(dc, box.left, box.top, box.right, box.bottom); });
        RECT inside = box;
        InflateRect(&inside, -1, -1);
        with_pen_and_brush(dc, face, 1, [&] { Ellipse(dc, inside.left, inside.top, inside.right, inside.bottom); });
        if (on) {
            RECT dot = box;
            InflateRect(&dot, -size * 3 / 10, -size * 3 / 10);
            with_pen_and_brush(dc, enabled ? g_palette.selection_text : ink, 1, [&] { Ellipse(dc, dot.left, dot.top, dot.right, dot.bottom); });
        }
    } else {
        fill(dc, box, face);
        frame(dc, box, edge);
        if (check == BST_CHECKED) {
            const int w = size;
            const POINT mark[] = {{box.left + w * 22 / 100, box.top + w * 52 / 100},
                                  {box.left + w * 42 / 100, box.top + w * 72 / 100},
                                  {box.left + w * 78 / 100, box.top + w * 30 / 100}};
            with_pen_and_brush(dc, enabled ? g_palette.selection_text : ink, std::max(1, scaled(button, 2)),
                               [&] { Polyline(dc, mark, static_cast<int>(std::size(mark))); });
        } else if (check == BST_INDETERMINATE) {
            RECT square = box;
            InflateRect(&square, -size / 4, -size / 4);
            fill(dc, square, enabled ? g_palette.selection_text : ink);
        }
    }

    const std::wstring label = text_of(button);
    FontScope font(dc, button);
    const bool multiline = (style & BS_MULTILINE) != 0;
    UINT format = DT_LEFT | (multiline ? DT_WORDBREAK : DT_SINGLELINE);
    if (hides(button, UISF_HIDEACCEL)) format |= DT_HIDEPREFIX;
    RECT text{box.right + scaled(button, 4), client.top, client.right, client.bottom};
    RECT measured = text;
    DrawTextW(dc, label.c_str(), -1, &measured, format | DT_CALCRECT);
    const int height = std::min<LONG>(measured.bottom - measured.top, client.bottom - client.top);
    text.top = client.top + (client.bottom - client.top - height) / 2;
    text.bottom = text.top + height;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ink);
    DrawTextW(dc, label.c_str(), -1, &text, format);
    if ((draw.uItemState & CDIS_FOCUS) && !hides(button, UISF_HIDEFOCUS)) {
        RECT focus{text.left - 1, text.top, std::min<LONG>(text.left + (measured.right - measured.left) + 1, client.right), text.bottom};
        SetTextColor(dc, g_palette.text);
        SetBkColor(dc, g_palette.window);
        DrawFocusRect(dc, &focus);
    }
    return CDRF_SKIPDEFAULT;
}

// A list view's column headers: the dark header theme draws the items; their text takes the colour of the DC.
LRESULT draw_header(const NMCUSTOMDRAW& draw) {
    if (draw.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
    if (draw.dwDrawStage == CDDS_ITEMPREPAINT) SetTextColor(draw.hdc, g_palette.text);
    return CDRF_DODEFAULT;
}

// ---- painting subclass: group boxes, the tab strip, spin buttons and disabled labels ----

// Where the visual style puts a group box's caption in the light window: 9 px from the box's left edge, at 96 and at
// 144 DPI alike (measured: the style does not scale it).
constexpr int kCaptionX = 9;

// A group box's frame in the border colour and its caption in the text colour, where the light window has it; the
// inside is left to what lies under it.
void paint_group_box(HWND box, HDC dc) {
    RECT client{};
    GetClientRect(box, &client);
    const std::wstring caption = text_of(box);
    FontScope font(dc, box);
    RECT measured{};
    UINT format = DT_LEFT | DT_SINGLELINE;
    if (hides(box, UISF_HIDEACCEL)) format |= DT_HIDEPREFIX;
    DrawTextW(dc, caption.empty() ? L" " : caption.c_str(), -1, &measured, format | DT_CALCRECT);
    const int line = client.top + (measured.bottom - measured.top) / 2;
    frame(dc, {client.left, line, client.right, client.bottom}, g_palette.border);
    if (caption.empty()) return;
    const int gap = scaled(box, 2);   // the frame line stops this far either side of the caption
    RECT text{client.left + kCaptionX, client.top, client.left + kCaptionX + (measured.right - measured.left),
              client.top + (measured.bottom - measured.top)};
    text.right = std::min<LONG>(text.right, client.right - kCaptionX - gap);
    fill(dc, {text.left - gap, text.top, text.right + gap, text.bottom}, g_palette.window);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, IsWindowEnabled(box) ? g_palette.text : g_palette.disabled_text);
    DrawTextW(dc, caption.c_str(), -1, &text, format | DT_END_ELLIPSIS);
}

// A disabled label (the visual style would emboss it): its text in the palette's disabled colour.
bool text_static(HWND label) {
    switch (GetWindowLongPtrW(label, GWL_STYLE) & SS_TYPEMASK) {
        case SS_LEFT:
        case SS_CENTER:
        case SS_RIGHT:
        case SS_SIMPLE:
        case SS_LEFTNOWORDWRAP: return true;
        default: return false;
    }
}

void paint_static(HWND label, HDC dc) {
    RECT client{};
    GetClientRect(label, &client);
    fill(dc, client, g_palette.window);
    const LONG_PTR style = GetWindowLongPtrW(label, GWL_STYLE);
    UINT format = DT_EXPANDTABS;
    switch (style & SS_TYPEMASK) {
        case SS_CENTER: format |= DT_CENTER | DT_WORDBREAK; break;
        case SS_RIGHT: format |= DT_RIGHT | DT_WORDBREAK; break;
        case SS_SIMPLE:
        case SS_LEFTNOWORDWRAP: format |= DT_LEFT | DT_SINGLELINE; break;
        default: format |= DT_LEFT | DT_WORDBREAK; break;
    }
    if (style & SS_NOPREFIX) format |= DT_NOPREFIX;
    else if (hides(label, UISF_HIDEACCEL)) format |= DT_HIDEPREFIX;
    const std::wstring text = text_of(label);
    FontScope font(dc, label);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, g_palette.disabled_text);
    DrawTextW(dc, text.c_str(), -1, &client, format);
}

// A vertical spin button pair (an up-down control) in the palette: two faces, a frame each and an arrow each.
void paint_up_down(HWND spin, HDC dc) {
    RECT client{};
    GetClientRect(spin, &client);
    const bool enabled = IsWindowEnabled(spin) != FALSE;
    POINT cursor{};
    GetCursorPos(&cursor);
    ScreenToClient(spin, &cursor);
    const bool pressing = GetCapture() == spin && (GetKeyState(VK_LBUTTON) & 0x8000) != 0;
    const int middle = (client.top + client.bottom) / 2;
    const RECT halves[2] = {{client.left, client.top, client.right, middle}, {client.left, middle, client.right, client.bottom}};
    for (int i = 0; i < 2; ++i) {
        const RECT& half = halves[i];
        fill(dc, half, enabled && pressing && PtInRect(&half, cursor) ? g_palette.border : g_palette.control);
        frame(dc, half, g_palette.border);
        const int width = half.right - half.left, height = half.bottom - half.top;
        const int arrow = std::max(2, std::min(width, height * 2) * 3 / 10);   // half the arrow's base
        const int cx = half.left + width / 2, cy = half.top + height / 2;
        const int tip = arrow / 2 + 1;
        const POINT up[] = {{cx - arrow, cy + tip / 2 + 1}, {cx + arrow, cy + tip / 2 + 1}, {cx, cy - tip}};
        const POINT down[] = {{cx - arrow, cy - tip / 2 - 1}, {cx + arrow, cy - tip / 2 - 1}, {cx, cy + tip}};
        with_pen_and_brush(dc, enabled ? g_palette.text : g_palette.disabled_text, 1,
                           [&] { Polygon(dc, i == 0 ? up : down, 3); });
    }
}

// The tab strip and the frame of the pane under it, in the palette; the tabs themselves are TCS_OWNERDRAWFIXED items,
// drawn by the parent's WM_DRAWITEM (on_drawitem), the selected one last: it is raised over its neighbours. The pages,
// which lie over the pane, are never painted over.
void paint_tabs(HWND tabs, HDC dc) {
    RECT client{};
    GetClientRect(tabs, &client);
    RECT display = client;
    TabCtrl_AdjustRect(tabs, FALSE, &display);
    const int saved = SaveDC(dc);
    ExcludeClipRect(dc, display.left, display.top, display.right, display.bottom);
    fill(dc, client, g_palette.window);
    const int count = TabCtrl_GetItemCount(tabs);
    const int selected = TabCtrl_GetCurSel(tabs);
    RECT first{};
    const int row_bottom = count > 0 && TabCtrl_GetItemRect(tabs, 0, &first) ? first.bottom : client.top;
    frame(dc, {client.left, row_bottom, client.right, client.bottom}, g_palette.border);
    const int lift = scaled(tabs, 2);
    const bool focused = GetFocus() == tabs;
    const HWND parent = GetParent(tabs);
    const auto paint_item = [&](int i) {
        RECT item{};
        if (!TabCtrl_GetItemRect(tabs, i, &item)) return;
        if (i == selected) {   // raised, and open towards the pane
            item.left -= lift;
            item.right += lift;
            item.top -= lift;
            item.bottom = row_bottom + 1;
        }
        item.top = std::max(item.top, client.top);
        const RECT edges[] = {{item.left, item.top, item.right, item.top + 1}, {item.left, item.top, item.left + 1, item.bottom},
                              {item.right - 1, item.top, item.right, item.bottom}};
        for (const RECT& edge : edges) fill(dc, edge, g_palette.border);
        DRAWITEMSTRUCT draw{};
        draw.CtlType = ODT_TAB;
        draw.CtlID = static_cast<UINT>(GetDlgCtrlID(tabs));
        draw.itemID = static_cast<UINT>(i);
        draw.itemAction = ODA_DRAWENTIRE;
        draw.itemState = (i == selected ? ODS_SELECTED : 0) | (i == selected && focused ? ODS_FOCUS : 0);
        draw.hwndItem = tabs;
        draw.hDC = dc;
        draw.rcItem = {item.left + 1, item.top + 1, item.right - 1, i == selected ? item.bottom : item.bottom - 1};
        SendMessageW(parent, WM_DRAWITEM, draw.CtlID, reinterpret_cast<LPARAM>(&draw));
        if (i == selected && focused && !hides(tabs, UISF_HIDEFOCUS)) {
            RECT focus = draw.rcItem;
            InflateRect(&focus, -lift, -lift);
            SetTextColor(dc, g_palette.text);
            SetBkColor(dc, g_palette.control);
            DrawFocusRect(dc, &focus);
        }
    };
    for (int i = 0; i < count; ++i)
        if (i != selected) paint_item(i);
    if (selected >= 0 && selected < count) paint_item(selected);   // last: over the edges of its neighbours
    RestoreDC(dc, saved);
}

// A multi-line edit box keeps DarkMode_Explorer for its dark scroll bars, but that class has no dark border: its client
// edge is painted over in the colours DarkMode_CFD gives a single-line box (light while it has the focus).
bool scrolling_edit(HWND edit) {
    const LONG_PTR style = GetWindowLongPtrW(edit, GWL_STYLE);
    return (style & ES_MULTILINE) && (style & (WS_VSCROLL | WS_HSCROLL));
}

// The client edge is SM_CXEDGE wide at the window's DPI: its outer line in the outer colour, the rest in the border colour.
void paint_edit_border(HWND edit) {
    if (!(GetWindowLongPtrW(edit, GWL_EXSTYLE) & WS_EX_CLIENTEDGE)) return;
    const HDC dc = GetWindowDC(edit);
    if (!dc) return;
    RECT rect{};
    GetWindowRect(edit, &rect);
    OffsetRect(&rect, -rect.left, -rect.top);
    const COLORREF outer = !IsWindowEnabled(edit) ? g_palette.border : GetFocus() == edit ? g_palette.selection_text : g_palette.disabled_text;
    const int edge = std::max(1, GetSystemMetricsForDpi(SM_CXEDGE, GetDpiForWindow(edit)));
    frame(dc, rect, outer);
    for (int ring = 1; ring < edge; ++ring) {
        InflateRect(&rect, -1, -1);
        frame(dc, rect, g_palette.border);
    }
    ReleaseDC(edit, dc);
}

template <typename Paint>
LRESULT paint_message(HWND window, UINT message, WPARAM wparam, Paint paint) {
    if (message == WM_PRINTCLIENT || (message == WM_PAINT && wparam)) {   // into a DC the caller gives, which it gets back as it was
        const auto dc = reinterpret_cast<HDC>(wparam);
        const int saved = SaveDC(dc);
        paint(window, dc);
        RestoreDC(dc, saved);
        return 0;
    }
    PAINTSTRUCT ps{};
    if (const HDC dc = BeginPaint(window, &ps)) paint(window, dc);
    EndPaint(window, &ps);
    return 0;
}

// Messages after which a control redraws parts of itself directly (not through WM_PAINT): it is painted again whole.
bool repaints_directly(UINT message) {
    return message == WM_SETTEXT || message == WM_ENABLE || message == WM_UPDATEUISTATE || message == WM_SETFOCUS ||
           message == WM_KILLFOCUS || message == BM_SETSTATE;
}

LRESULT CALLBACK subclass_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR kind) {
    try {
        if (message == WM_NCDESTROY) {
            RemoveWindowSubclass(window, subclass_proc, id);
            return DefSubclassProc(window, message, wparam, lparam);
        }
        if (g_state.dark) {
            const bool paint = message == WM_PAINT || message == WM_PRINTCLIENT;
            switch (static_cast<Kind>(kind)) {
                case Kind::Dialog:   // a page: its tab texture (EnableThemeDialogTexture), once it has been painted in
                    // light mode, would answer these itself, and a control painting its edges from its parent (a push
                    // button, through DrawThemeParentBackground) would get the light texture
                    if (message == WM_ERASEBKGND || message == WM_PRINTCLIENT) {
                        RECT client{};
                        GetClientRect(window, &client);
                        FillRect(reinterpret_cast<HDC>(wparam), &client, window_brush());
                        return message == WM_ERASEBKGND ? 1 : 0;
                    }
                    break;
                case Kind::Tab:
                    if (message == WM_ERASEBKGND) return 1;   // all of it is painted in WM_PAINT
                    if (paint) return paint_message(window, message, wparam, paint_tabs);
                    break;
                case Kind::GroupBox:
                    if (paint) return paint_message(window, message, wparam, paint_group_box);
                    if (repaints_directly(message)) {
                        const LRESULT result = DefSubclassProc(window, message, wparam, lparam);
                        InvalidateRect(window, nullptr, FALSE);
                        return result;
                    }
                    break;
                case Kind::Static:
                    if (paint && !IsWindowEnabled(window) && text_static(window)) return paint_message(window, message, wparam, paint_static);
                    break;
                case Kind::UpDown:
                    if (paint && !(GetWindowLongPtrW(window, GWL_STYLE) & UDS_HORZ)) return paint_message(window, message, wparam, paint_up_down);
                    break;
                case Kind::Edit:   // a multi-line box: its border
                    if (message == WM_NCPAINT) {
                        const LRESULT result = DefSubclassProc(window, message, wparam, lparam);
                        paint_edit_border(window);
                        return result;
                    }
                    if (message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_ENABLE) {
                        const LRESULT result = DefSubclassProc(window, message, wparam, lparam);
                        RedrawWindow(window, nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE | RDW_NOCHILDREN);
                        return result;
                    }
                    break;
                case Kind::ListView:   // its header's custom draw comes to the list view, which would not pass our answer on
                    if (message == WM_NOTIFY && lparam) {
                        const auto& header = *reinterpret_cast<const NMHDR*>(lparam);
                        if (header.code == NM_CUSTOMDRAW && header.hwndFrom == ListView_GetHeader(window))
                            return draw_header(*reinterpret_cast<const NMCUSTOMDRAW*>(lparam));
                    }
                    break;
                default: break;
            }
        }
    } catch (...) {   // nothing may unwind into user32
    }
    return DefSubclassProc(window, message, wparam, lparam);
}

void set_subclass(HWND control, Kind kind, bool dark) {
    if (dark) SetWindowSubclass(control, subclass_proc, kSubclassId, static_cast<DWORD_PTR>(kind));
    else RemoveWindowSubclass(control, subclass_proc, kSubclassId);
}

// ---- apply ----

// SetWindowTheme(nullptr, nullptr) drops the association again: the control draws as it did before.
void set_theme(HWND window, bool dark, const wchar_t* dark_class) { SetWindowTheme(window, dark ? dark_class : nullptr, nullptr); }

// Visual styles off (an empty class matches no theme), so the control draws classically with the colours it is given.
void set_classic(HWND window, bool dark) {
    if (dark) SetWindowTheme(window, L"", L"");
    else SetWindowTheme(window, nullptr, nullptr);
}

void set_style(HWND window, LONG_PTR bits, bool on) {
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    const LONG_PTR wanted = on ? style | bits : style & ~bits;
    if (wanted != style) SetWindowLongPtrW(window, GWL_STYLE, wanted);
}

void apply_to_control(HWND control, bool dark) {
    allow_dark(control, dark);
    const Kind kind = kind_of(control);
    switch (kind) {
        case Kind::Button:
        case Kind::CheckBox:   // drawn by draw_check_box; the theme only keeps NM_CUSTOMDRAW coming
        case Kind::ScrollBar: set_theme(control, dark, L"DarkMode_Explorer"); break;
        case Kind::Edit:
            if (scrolling_edit(control)) {   // dark scroll bars; the border is painted by subclass_proc
                set_theme(control, dark, L"DarkMode_Explorer");
                set_subclass(control, kind, dark);
            } else {
                set_theme(control, dark, L"DarkMode_CFD");   // a dark border
            }
            break;
        case Kind::GroupBox:
        case Kind::Static:
        case Kind::UpDown: set_subclass(control, kind, dark); break;
        case Kind::Tab:   // owner-drawn items in dark mode only: the style turns the whole control classic
            set_style(control, TCS_OWNERDRAWFIXED, dark);
            set_subclass(control, kind, dark);
            break;
        case Kind::ComboBox: {
            set_theme(control, dark, L"DarkMode_CFD");
            COMBOBOXINFO info{};
            info.cbSize = sizeof info;
            if (GetComboBoxInfo(control, &info) && info.hwndList) {   // the drop-down list's scroll bar
                allow_dark(info.hwndList, dark);
                set_theme(info.hwndList, dark, L"DarkMode_Explorer");
            }
            break;
        }
        case Kind::ListView:
            // Light: a new list view's values. The text colours CLR_DEFAULT follow the system colours by themselves; the
            // background cannot go back to following them (LVM_SETBKCOLOR takes CLR_DEFAULT for black), so it is the
            // system window colour of the moment, set again on every WM_SYSCOLORCHANGE (on_syscolor_change).
            set_theme(control, dark, L"DarkMode_Explorer");   // scroll bars
            ListView_SetBkColor(control, dark ? g_palette.control : GetSysColor(COLOR_WINDOW));
            ListView_SetTextColor(control, dark ? g_palette.text : CLR_DEFAULT);
            ListView_SetTextBkColor(control, dark ? g_palette.control : CLR_DEFAULT);
            if (const HWND tips = ListView_GetToolTips(control)) set_theme(tips, dark, L"DarkMode_Explorer");
            set_subclass(control, kind, dark);   // the header's text colour
            break;
        case Kind::Header: set_theme(control, dark, L"DarkMode_ItemsView"); break;
        case Kind::Trackbar:   // painted through on_notify; its value tip follows the theme
            SetWindowTheme(control, nullptr, nullptr);   // its own theme, unchanged; the WM_THEMECHANGED drops what it cached
            if (const auto tips = reinterpret_cast<HWND>(SendMessageW(control, TBM_GETTOOLTIPS, 0, 0))) set_theme(tips, dark, L"DarkMode_Explorer");
            break;
        case Kind::Progress:
            set_classic(control, dark);   // a themed bar ignores the colours below
            SendMessageW(control, PBM_SETBKCOLOR, 0, static_cast<LPARAM>(dark ? g_palette.control : CLR_DEFAULT));
            SendMessageW(control, PBM_SETBARCOLOR, 0, static_cast<LPARAM>(dark ? g_palette.selection : CLR_DEFAULT));
            break;
        case Kind::Dialog: set_subclass(control, kind, dark); break;   // a page: its background (subclass_proc)
        case Kind::Other: break;
    }
}

// A descendant this thread made (a window of another thread or process is never touched, nor sent to and waited for).
bool own(HWND window) { return GetWindowThreadProcessId(window, nullptr) == GetCurrentThreadId(); }

BOOL CALLBACK apply_to_child(HWND child, LPARAM dark) {
    if (own(child)) apply_to_control(child, dark != 0);
    return TRUE;
}

// What a top-level window owes its common controls on WM_SYSCOLORCHANGE: the message itself (they re-read the system
// colours they draw with).
BOOL CALLBACK forward_syscolor_change(HWND child, LPARAM) {
    if (own(child)) SendMessageW(child, WM_SYSCOLORCHANGE, 0, 0);
    return TRUE;
}

// A list view of a dialog switched back to light: the system window colour as it is now (apply_to_control says why).
BOOL CALLBACK reset_list_background(HWND child, LPARAM) {
    if (own(child) && kind_of(child) == Kind::ListView && ListView_GetBkColor(child) != GetSysColor(COLOR_WINDOW)) {
        ListView_SetBkColor(child, GetSysColor(COLOR_WINDOW));
        InvalidateRect(child, nullptr, TRUE);
    }
    return TRUE;
}

unsigned g_apply_count = 0;

// The decision again; the process's app mode follows a switch. color_set ("ImmersiveColorSet": the app mode or the
// accent colour changed): uxtheme re-reads its colour policy while the process stays dark (a switch does it in
// set_app_mode).
void reevaluate(bool color_set) {
    const bool was_dark = g_state.dark;
    g_state.dark = evaluate();
    if (g_state.dark != was_dark) set_app_mode();
    else if (color_set && g_state.dark && g_state.refresh_immersive_color_policy_state) g_state.refresh_immersive_color_policy_state();
}

// Applies the decision to a dialog painted otherwise: true when it did. A dialog that already shows the decision is left
// as it is (an accent colour change, a wallpaper slideshow's every few minutes, repaints nothing).
bool follow(HWND dialog) {
    if ((painted(dialog) == Painted::Dark) == g_state.dark) return false;
    apply(dialog);
    return true;
}

} // namespace

bool should_use_dark(Mode mode, std::optional<unsigned long> apps_use_light_theme, bool high_contrast) {
    if (high_contrast) return false;   // the user's High Contrast colours win
    switch (mode) {
        case Mode::Dark: return true;
        case Mode::Light: return false;
        case Mode::Auto: break;
    }
    return apps_use_light_theme.has_value() && *apps_use_light_theme == 0;
}

bool dark_classes_available(unsigned long build) { return build >= kDarkClassesBuild; }

bool read_apps_use_light_theme(std::optional<unsigned long>& value) {
    value.reset();
    DWORD data = 0, size = sizeof data;
    if (RegGetValueW(HKEY_CURRENT_USER, kPersonalizeKey, L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &data, &size) != ERROR_SUCCESS)
        return false;
    value = data;
    return true;
}

bool high_contrast_active() {
    HIGHCONTRASTW info{};
    info.cbSize = sizeof info;
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof info, &info, 0) && (info.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

void init(Mode mode) {
    g_state.mode = mode;
    const bool was_dark = g_state.dark;
    g_state.dark = evaluate();
    if (g_state.dark || was_dark) set_app_mode();   // a process that never was dark stays as 1.0 left it
}

bool dark_active() { return g_state.dark; }

void refresh() { reevaluate(true); }

const Palette& palette() { return g_palette; }

unsigned apply_count() { return g_apply_count; }

void apply(HWND dialog) {
    if (!dialog || !IsWindow(dialog)) return;
    const bool dark = g_state.dark;
    const Painted before = painted(dialog);
    if (!dark && before == Painted::Never) return;   // never painted dark: the window stays exactly as 1.0 drew it
    const bool was_dark = before == Painted::Dark;
    ++g_apply_count;
    set_painted(dialog, dark ? Painted::Dark : Painted::Restored);
    const bool top_level = (GetWindowLongPtrW(dialog, GWL_STYLE) & WS_CHILD) == 0;
    if (top_level) set_title_bar(dialog, dark);
    allow_dark(dialog, dark);
    EnumChildWindows(dialog, apply_to_child, dark ? 1 : 0);   // every descendant: the pages and their controls too
    if (top_level && dark != was_dark) repaint_title_bar(dialog);
    RedrawWindow(dialog, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

bool on_ctlcolor(HWND, UINT msg, WPARAM wparam, LPARAM lparam, INT_PTR* result) {
    if (!g_state.dark || !result) return false;
    const auto dc = reinterpret_cast<HDC>(wparam);
    const auto control = reinterpret_cast<HWND>(lparam);
    switch (msg) {
        case WM_CTLCOLORDLG: *result = reinterpret_cast<INT_PTR>(window_brush()); return true;
        case WM_CTLCOLORSTATIC:   // statics, check boxes, group boxes, trackbars, read-only and disabled edit boxes
        case WM_CTLCOLORBTN:
            SetTextColor(dc, !control || IsWindowEnabled(control) ? g_palette.text : g_palette.disabled_text);
            SetBkColor(dc, g_palette.window);
            if (kind_of(control) != Kind::Edit) SetBkMode(dc, TRANSPARENT);   // an edit box paints its text opaquely
            *result = reinterpret_cast<INT_PTR>(window_brush());
            return true;
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
            SetTextColor(dc, g_palette.text);
            SetBkColor(dc, g_palette.control);
            *result = reinterpret_cast<INT_PTR>(control_brush());
            return true;
        default: return false;
    }
}

bool on_notify(HWND, LPARAM lparam, INT_PTR* result) {
    if (!g_state.dark || !result || !lparam) return false;
    auto& header = *reinterpret_cast<NMHDR*>(lparam);
    if (header.code != NM_CUSTOMDRAW) return false;
    switch (kind_of(header.hwndFrom)) {
        case Kind::Trackbar: *result = draw_trackbar(*reinterpret_cast<const NMCUSTOMDRAW*>(lparam)); return true;
        case Kind::CheckBox: *result = draw_check_box(*reinterpret_cast<const NMCUSTOMDRAW*>(lparam)); return true;
        case Kind::ListView: *result = draw_list(*reinterpret_cast<NMLVCUSTOMDRAW*>(lparam)); return true;
        default: return false;   // a list view's header: its custom draw goes to the list view, whose subclass answers it
    }
}

// Tab items (TCS_OWNERDRAWFIXED, set in dark mode only): filled from the palette, the selected one lighter, and their text.
bool on_drawitem(HWND, LPARAM lparam) {
    const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
    if (!g_state.dark || !item || item->CtlType != ODT_TAB) return false;
    wchar_t buffer[128] = {};
    TCITEMW tab{};
    tab.mask = TCIF_TEXT;
    tab.pszText = buffer;
    tab.cchTextMax = static_cast<int>(std::size(buffer));
    if (!TabCtrl_GetItem(item->hwndItem, static_cast<int>(item->itemID), &tab) || !tab.pszText) tab.pszText = buffer;
    const HDC dc = item->hDC;
    RECT rect = item->rcItem;
    const bool selected = (item->itemState & ODS_SELECTED) != 0;
    const int saved = SaveDC(dc);
    FillRect(dc, &rect, selected ? control_brush() : window_brush());
    SetTextColor(dc, g_palette.text);
    SetBkMode(dc, TRANSPARENT);
    if (const auto font = reinterpret_cast<HFONT>(SendMessageW(item->hwndItem, WM_GETFONT, 0, 0))) SelectObject(dc, font);
    UINT format = DT_CENTER | DT_VCENTER | DT_SINGLELINE;
    if (hides(item->hwndItem, UISF_HIDEACCEL)) format |= DT_HIDEPREFIX;
    DrawTextW(dc, tab.pszText, -1, &rect, format);
    RestoreDC(dc, saved);
    return true;
}

bool on_setting_change(HWND dialog, LPARAM lparam) {
    if (!dialog || !IsWindow(dialog)) return false;
    // Every setting change is looked at: High Contrast switched on or off comes with another area, and the decision
    // itself says what changed.
    const auto* area = reinterpret_cast<const wchar_t*>(lparam);
    reevaluate(area && CompareStringOrdinal(area, -1, L"ImmersiveColorSet", -1, TRUE) == CSTR_EQUAL);
    return follow(dialog);
}

void on_syscolor_change(HWND dialog) {
    if (!dialog || !IsWindow(dialog)) return;
    EnumChildWindows(dialog, forward_syscolor_change, 0);   // in every mode: a 1.0 window's lists follow the colours then
    refresh();
    // A dialog switched back to light while the old colours were still in place (the setting change can come first)
    // gets its list views' background from the new ones.
    if (!follow(dialog) && painted(dialog) == Painted::Restored) EnumChildWindows(dialog, reset_list_background, 0);
}

} // namespace kokoro_sapi::settings::theme
