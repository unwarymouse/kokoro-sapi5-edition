// The settings window (spec 3.3): a tab control hosting the Voice and Speech text pages, the Test group, the status
// line, the default-voice check box and OK / Cancel / Apply; the helpers the pages share; and the --selftest.
#include "main_dialog.h"
#include <commctrl.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <initguid.h>   // defines the GUIDs of the two headers below (PROPID_ACC_NAME, LiveSetting_Property_GUID) here
#include <oleacc.h>
#include <UIAutomation.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <initializer_list>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
#include "bias.h"
#include "host_client.h"
#include "lexicon.h"
#include "paths.h"
#include "resource.h"
#include "speak_test.h"
#include "text_page.h"
#include "text_split.h"
#include "theme.h"
#include "utf.h"
#include "voice_page.h"
#include "voices_model.h"

namespace kokoro_sapi::settings {

namespace {
constexpr wchar_t kTitle[] = L"Kokoro TTS";
constexpr UINT kRelayout = WM_APP + 1;   // posted after a DPI change: places the pages once the dialog has rescaled
constexpr UINT kCheckDone = WM_APP + 2;  // posted by the voice check's thread as its last act

std::wstring join(const std::vector<std::wstring>& lines) {
    std::wstring text;
    for (const std::wstring& line : lines) text += (text.empty() ? L"" : L" ") + line;
    return text;
}

class MainDialog {
public:
    explicit MainDialog(const DialogContext& ctx) : ctx_(ctx) {}
    BOOL init(HWND hwnd);
    INT_PTR command(int id, int code);
    INT_PTR forward_to_page(WPARAM wparam, LPARAM lparam);   // a WM_COMMAND command() declined
    INT_PTR notify(const NMHDR* header);
    void layout_pages();
    void destroy();
    bool owns(HWND window) const { return window == hwnd_ || IsChild(hwnd_, window); }
    void cycle_page(int step);   // Ctrl+Tab and Ctrl+Shift+Tab, from the message filter
    void check_done();           // kCheckDone: the voice check's result, on the UI thread
    int checks_started() const { return checks_started_; }   // for the self-test

    VoicePage voice;
    TextPage text;

private:
    void show_page(int index, bool focus_first);
    bool apply(bool with_default_voice);
    void speak();
    void say(const std::wstring& sentence);   // through SAPI, asynchronously
    void start_check();
    void stop_check();
    void report(const std::wstring& line);
    void close(int result);
    void on_change() { if (ready_) update_apply(); }
    void update_apply();
    void set_status(const std::wstring& line);
    bool interactive() const { return !ctx_.selftest; }   // the hidden self-test window never moves the focus
    HWND item(int id) const { return GetDlgItem(hwnd_, id); }
    HWND page_window(int index) const { return index == 0 ? voice.hwnd() : text.hwnd(); }

    DialogContext ctx_;
    HWND hwnd_ = nullptr;
    SpeakTester tester_;
    HHOOK filter_ = nullptr;
    HICON icons_[2] = {};
    int page_ = 0;
    bool default_saved_ = false;   // the default-voice check box as last read from or written to the registry
    bool ready_ = false;           // set up: page notifications may recompute Apply

    // The voice check (spec 3.4: the window's health check): HostClient::connect to the active voice's host on a thread
    // of its own, when the window opens and before each Speak. The host it starts is the one the engine then uses.
    std::thread check_thread_;
    std::atomic<bool> check_abort_{false};
    bool check_running_ = false;       // UI thread: a check was started and its kCheckDone not handled yet
    std::wstring checking_voice_;      // UI thread: the voice that check connects to
    bool check_ok_ = false;            // written by the check's thread before it posts kCheckDone, read after the join
    std::wstring check_error_;         // the same
    bool speak_after_check_ = false;   // Speak waits for the check, then says sentence_
    std::wstring sentence_;
    bool ready_said_ = false;          // "Voice ready." is said once (and again after a failure)
    std::wstring start_problems_;      // the Speech text tab's problems at start, said again with the first check's result
    int checks_started_ = 0;
};

MainDialog* g_dialog = nullptr;   // the settings window, for the message filter (one per process)

// The modal loop hands every message to WH_MSGFILTER hooks (MSGF_DIALOGBOX) before IsDialogMessage, which would take
// Ctrl+Tab for a plain Tab. Ctrl+Tab / Ctrl+PageDown and Ctrl+Shift+Tab / Ctrl+PageUp switch pages, as in a property
// sheet; messages for the Replacement and Swear words dialogs and for message boxes pass untouched.
LRESULT CALLBACK message_filter(int code, WPARAM wparam, LPARAM lparam) {
    try {
        if (code == MSGF_DIALOGBOX && g_dialog && lparam) {
            const MSG& m = *reinterpret_cast<const MSG*>(lparam);
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0, alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
            if (m.message == WM_KEYDOWN && ctrl && !alt && g_dialog->owns(m.hwnd)) {
                int step = 0;
                if (m.wParam == VK_TAB) step = (GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1;
                else if (m.wParam == VK_NEXT) step = 1;
                else if (m.wParam == VK_PRIOR) step = -1;
                if (step != 0) {
                    g_dialog->cycle_page(step);
                    return 1;
                }
            }
        }
    } catch (...) {   // nothing may unwind into user32
    }
    return CallNextHookEx(nullptr, code, wparam, lparam);
}

BOOL MainDialog::init(HWND hwnd) {
    hwnd_ = hwnd;
    const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
    const UINT dpi = GetDpiForWindow(hwnd);
    const int metrics[2][2] = {{SM_CXICON, SM_CYICON}, {SM_CXSMICON, SM_CYSMICON}};
    for (int i = 0; i < 2; ++i) {
        icons_[i] = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetricsForDpi(metrics[i][0], dpi),
                                                  GetSystemMetricsForDpi(metrics[i][1], dpi), LR_DEFAULTCOLOR));
        SendMessageW(hwnd, WM_SETICON, i == 0 ? ICON_BIG : ICON_SMALL, reinterpret_cast<LPARAM>(icons_[i]));
    }
    const HWND tabs = item(IDC_TABS);
    const wchar_t* const names[] = {L"Voice", L"Speech text"};
    for (int i = 0; i < 2; ++i) {
        TCITEMW tab{};
        tab.mask = TCIF_TEXT;
        tab.pszText = const_cast<LPWSTR>(names[i]);
        TabCtrl_InsertItem(tabs, i, &tab);
    }
    const auto changed = [this] { on_change(); };
    const auto status = [this](const std::wstring& line) { set_status(line); };
    const auto test_sentence = [this] {   // Test voice ends a Speak still running (or waiting for the voice check) first
        speak_after_check_ = false;
        tester_.stop();
        return window_text(item(IDC_TEST_TEXT));
    };
    const auto offer_sample = [this](const std::wstring& sample) {   // a sentence the user typed stays
        if (is_sample_sentence(window_text(item(IDC_TEST_TEXT)))) SetDlgItemTextW(hwnd_, IDC_TEST_TEXT, sample.c_str());
    };
    SetDlgItemTextW(hwnd, IDC_TEST_TEXT, sample_sentence("en-US").c_str());   // before the voices are listed: selecting one offers its language's
    voice.create(instance, hwnd, ctx_, {changed, status, test_sentence, offer_sample});
    text.create(instance, hwnd, ctx_.lexicon_path, {changed, status});
    if (!voice.hwnd() || !text.hwnd()) {
        close(-1);
        return FALSE;
    }
    for (int i = 0; i < 2; ++i) {
        EnableThemeDialogTexture(page_window(i), ETDT_ENABLETAB);
        SetWindowTextW(page_window(i), names[i]);   // the page's accessible name: its tab's text, as a property page has
    }
    layout_pages();
    theme::apply(hwnd);   // the window and both pages, dark when Windows apps are (nothing changes in light mode)
    std::vector<std::wstring> voice_problems, text_problems;
    voice.load(voice_problems);
    text.load(text_problems);
    const bool voice_files_ok = voice_problems.empty();
    start_problems_ = join(text_problems);
    default_saved_ = default_voice_is_kokoro();
    CheckDlgButton(hwnd, IDC_DEFAULT_VOICE, default_saved_ ? BST_CHECKED : BST_UNCHECKED);
    make_live_region(item(IDC_STATUS));
    voice_problems.insert(voice_problems.end(), text_problems.begin(), text_problems.end());
    set_status(join(voice_problems));
    show_page(0, false);
    ready_ = true;
    update_apply();
    g_dialog = this;
    filter_ = SetWindowsHookExW(WH_MSGFILTER, message_filter, nullptr, GetCurrentThreadId());
    if (interactive()) SetFocus(GetDlgItem(voice.hwnd(), IDC_VOICE_LIST));   // what the window is about comes first
    // The voice's files first (load() said what is wrong with them), then its host: never one for a model that is not there.
    if (ctx_.check_voice && voice_files_ok) start_check();
    return FALSE;   // the focus is set
}

void MainDialog::destroy() {
    stop_check();
    if (filter_) UnhookWindowsHookEx(filter_);
    filter_ = nullptr;
    if (g_dialog == this) g_dialog = nullptr;
    for (HICON& icon : icons_) {
        if (icon) DestroyIcon(icon);
        icon = nullptr;
    }
}

// The pages fill the tab's display area and follow the tab control in the z-order, which is the Tab order: tab strip,
// the page shown, then the controls below the tabs.
void MainDialog::layout_pages() {
    const HWND tabs = item(IDC_TABS);
    if (!tabs || !voice.hwnd() || !text.hwnd()) return;
    RECT area{};
    GetWindowRect(tabs, &area);
    MapWindowPoints(HWND_DESKTOP, hwnd_, reinterpret_cast<POINT*>(&area), 2);
    TabCtrl_AdjustRect(tabs, FALSE, &area);
    for (const HWND page : {text.hwnd(), voice.hwnd()})
        SetWindowPos(page, tabs, area.left, area.top, area.right - area.left, area.bottom - area.top, SWP_NOACTIVATE);
}

// Shows page `index`. The focus moves to its first control when asked to, or when it was on the page being hidden.
void MainDialog::show_page(int index, bool focus_first) {
    index = std::clamp(index, 0, 1);
    const HWND shown = page_window(index), hidden = page_window(1 - index);
    const HWND focus = GetFocus();
    ShowWindow(shown, SW_SHOW);
    page_ = index;
    if (interactive() && (focus_first || (focus && IsChild(hidden, focus)))) {
        if (const HWND first = GetNextDlgTabItem(shown, nullptr, FALSE))
            SendMessageW(hwnd_, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(first), TRUE);
    }
    ShowWindow(hidden, SW_HIDE);
}

// Ctrl+Tab on the tab strip leaves the focus there (the strip announces the new tab); anywhere else it moves into the
// new page, to its first control.
void MainDialog::cycle_page(int step) {
    const int next = ((page_ + step) % 2 + 2) % 2;
    const HWND tabs = item(IDC_TABS);
    TabCtrl_SetCurSel(tabs, next);
    show_page(next, GetFocus() != tabs);
}

INT_PTR MainDialog::notify(const NMHDR* header) {
    if (header->idFrom != IDC_TABS || header->code != TCN_SELCHANGE) return FALSE;
    show_page(TabCtrl_GetCurSel(header->hwndFrom), false);   // arrows on the tab strip keep the focus on it
    return TRUE;
}

INT_PTR MainDialog::command(int id, int code) {
    switch (id) {
        case IDC_SPEAK: speak(); return TRUE;
        case IDC_STOP:
            speak_after_check_ = false;   // a Speak still waiting for the voice check says nothing either
            tester_.stop();
            voice.stop_test();
            return TRUE;
        case IDC_DEFAULT_VOICE:
            if (code == BN_CLICKED) update_apply();
            return TRUE;
        case IDC_TEST_TEXT:   // Enter in the test sentence speaks it rather than closing the window
            if (code == EN_SETFOCUS) SendMessageW(hwnd_, DM_SETDEFID, IDC_SPEAK, 0);
            else if (code == EN_KILLFOCUS) SendMessageW(hwnd_, DM_SETDEFID, IDOK, 0);
            return TRUE;
        case IDC_APPLY: apply(true); return TRUE;
        case IDOK:
            if (apply(true)) close(IDOK);
            else if (interactive())
                MessageBoxW(hwnd_, (L"Not everything could be saved. " + window_text(item(IDC_STATUS))).c_str(), kTitle, MB_OK | MB_ICONWARNING);
            return TRUE;
        case IDCANCEL: close(IDCANCEL); return TRUE;   // nothing is written
        default: return FALSE;
    }
}

// IsDialogMessage sends Enter on a focused push button to the top dialog as that button's BN_CLICKED, so Enter on a
// page's button (Reset, Add...) arrives here, not at the page (DS_CONTROL). As a property sheet does, the command goes
// on to the page that owns the control.
INT_PTR MainDialog::forward_to_page(WPARAM wparam, LPARAM lparam) {
    const auto control = reinterpret_cast<HWND>(lparam);
    const HWND page = control ? GetParent(control) : nullptr;
    if (!page || (page != voice.hwnd() && page != text.hwnd())) return FALSE;
    SendMessageW(page, WM_COMMAND, wparam, lparam);
    return TRUE;
}

// Writes what differs from what is stored: the voice settings and the speech text rules, and with
// `with_default_voice` (Apply and OK; Speak leaves it alone) the default Windows voice.
bool MainDialog::apply(bool with_default_voice) {
    std::vector<std::wstring> errors;
    bool wrote = false, no_default = false;
    std::wstring error;
    if (voice.changed()) {
        if (voice.apply(error)) wrote = true;
        else errors.push_back(error);
    }
    if (text.changed()) {
        error.clear();
        if (text.apply(error)) wrote = true;
        else errors.push_back(error);
    }
    const bool want_default = IsDlgButtonChecked(hwnd_, IDC_DEFAULT_VOICE) == BST_CHECKED;
    if (with_default_voice && want_default != default_saved_) {
        if (set_default_voice_to_kokoro(want_default)) {
            default_saved_ = want_default;
            wrote = true;
            no_default = !want_default && !default_voice_is_set();
        } else {
            errors.push_back(L"The default Windows voice could not be changed.");
        }
    }
    if (!errors.empty()) set_status(join(errors));
    else if (no_default) set_status(L"Settings saved. Windows now picks a default voice itself, which can still be Kokoro TTS: choose one in Control Panel, Speech.");
    else if (wrote) set_status(L"Settings saved. Programs pick up the new voice with their next sentence.");
    update_apply();
    return errors.empty();
}

// Applies the pages first: the engine reads the settings and the speech text rules at its next Speak, so the test says
// what the window shows. The default-voice check box waits for Apply or OK: a test never changes the default Windows
// voice. Then the voice check, as when the window opens: the voice's files, then its host. SAPI speaks asynchronously
// and keeps an engine's failure to itself, so a voice that cannot start is reported here, before anything is said.
void MainDialog::speak() {
    voice.stop_test();   // one voice speaks at a time
    speak_after_check_ = false;   // a sentence still waiting for the voice check gives way to this one, also when this one is refused
    apply(false);
    const std::wstring sentence = window_text(item(IDC_TEST_TEXT));
    if (std::all_of(sentence.begin(), sentence.end(), [](wchar_t c) { return is_text_space(c); })) {   // empty, or only spaces
        set_status(L"Type a sentence to speak first.");
        return;
    }
    const std::wstring problem = voice.files_problem();   // no host is started for a model that is not there
    if (!problem.empty()) {
        set_status(problem);
        return;
    }
    if (!ctx_.check_voice) {
        say(sentence);
        return;
    }
    sentence_ = sentence;
    speak_after_check_ = true;
    start_check();   // check_done says the sentence, or why the voice could not start
}

void MainDialog::say(const std::wstring& sentence) {
    std::wstring error;
    if (!tester_.speak(sentence, error)) set_status(error);
}

// One check at a time: a Speak during a check waits for that one (check_done starts another when the active voice
// changed meanwhile). The window stays responsive: the connect runs on the check's own thread, which posts kCheckDone.
void MainDialog::start_check() {
    if (check_running_) return;
    HostLocation where;
    where.host_exe = join_path(join_path(ctx_.install_dir, L"bin"), L"KokoroSapiHost.exe");
    where.model_dir = ctx_.model_dir;
    where.espeak_data = join_path(ctx_.install_dir, L"espeak-ng-data");
    where.pipe_override = ctx_.test_pipe;   // the self-test's own host, never the user's
    where.idle_seconds = ctx_.test_idle_seconds;
    checking_voice_ = voice.active_id();
    check_abort_ = false;
    check_ok_ = false;
    check_error_.clear();
    const HWND hwnd = hwnd_;
    try {
        check_thread_ = std::thread([this, where, hwnd] {
            try {
                HostClient client;
                std::wstring error;
                const auto result = client.connect(where, kHostConnectTimeoutMs, [this] { return check_abort_.load(); }, error);
                check_ok_ = result == HostClient::ConnectResult::Ok;
                if (!check_ok_) check_error_ = error.empty() ? std::wstring(L"the voice host did not answer") : error;
            } catch (...) {   // nothing may leave the thread
                check_ok_ = false;
                check_error_ = L"the check failed unexpectedly";
            }
            PostMessageW(hwnd, kCheckDone, 0, 0);   // the connection is closed by now; the host stays for the engine
        });
    } catch (const std::system_error&) {
        check_error_ = L"the check could not be started";
        PostMessageW(hwnd_, kCheckDone, 0, 0);
    }
    check_running_ = true;
    ++checks_started_;
}

void MainDialog::check_done() {
    if (!check_running_) return;
    if (check_thread_.joinable()) check_thread_.join();   // it has posted its last message: this returns at once
    check_running_ = false;
    const bool speak_now = speak_after_check_;
    speak_after_check_ = false;
    // Another voice became the active one meanwhile: this result, good or bad, is not about it and is dropped. A Speak
    // that waits gets a check of the active voice instead.
    if (checking_voice_ != voice.active_id()) {
        if (speak_now) {
            speak_after_check_ = true;
            start_check();
        }
        return;
    }
    if (!check_ok_) {
        ready_said_ = false;
        report(L"The voice could not start: " + check_error_ + L". Check the logs in %LOCALAPPDATA%\\Kokoro TTS\\logs.");
        return;
    }
    if (!ready_said_) {
        ready_said_ = true;
        report(L"Voice ready: " + voice.active_name() + L".");
    }
    if (speak_now) say(sentence_);
}

// Closing the window ends a check that still runs: the connect polls check_abort_ every 50 ms.
void MainDialog::stop_check() {
    check_abort_ = true;
    if (check_thread_.joinable()) check_thread_.join();
    check_running_ = false;
}

// A line from the voice check; the Speech text tab's problems found at start go with the first one.
void MainDialog::report(const std::wstring& line) {
    set_status(start_problems_.empty() ? line : line + L" " + start_problems_);
    start_problems_.clear();
}

void MainDialog::close(int result) {
    if (ctx_.selftest) DestroyWindow(hwnd_);   // the self-test's window is modeless
    else EndDialog(hwnd_, result);
}

void MainDialog::update_apply() {
    const bool default_changed = (IsDlgButtonChecked(hwnd_, IDC_DEFAULT_VOICE) == BST_CHECKED) != default_saved_;
    const bool dirty = voice.changed() || text.changed() || default_changed;
    const HWND apply_button = item(IDC_APPLY);
    if (!dirty && GetFocus() == apply_button)   // pressed from the keyboard: OK is the next step, not the tab strip
        SendMessageW(hwnd_, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(item(IDOK)), TRUE);
    enable_control(apply_button, dirty);
}

void MainDialog::set_status(const std::wstring& line) {
    const HWND status = item(IDC_STATUS);
    SetWindowTextW(status, line.c_str());
    if (!line.empty()) NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, status, OBJID_CLIENT, CHILDID_SELF);
}

// ---- self-test ----

// Each check on a line: OutputDebugStringW, and stderr when the parent passed one, else the parent's console.
class SelfTestLog {
public:
    SelfTestLog() {
        const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
        if (err && err != INVALID_HANDLE_VALUE) {
            out_ = err;
        } else if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            out_ = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            owned_ = out_ != INVALID_HANDLE_VALUE;
        }
    }
    SelfTestLog(const SelfTestLog&) = delete;
    SelfTestLog& operator=(const SelfTestLog&) = delete;
    ~SelfTestLog() {
        if (owned_) CloseHandle(out_);
    }
    void line(const std::wstring& text) {
        OutputDebugStringW((L"KokoroVoiceSettings self-test: " + text + L"\n").c_str());
        if (out_ == INVALID_HANDLE_VALUE) return;
        const std::string bytes = to_utf8(text + L"\n");
        DWORD written = 0;
        WriteFile(out_, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    }
    void check(bool ok, const std::wstring& what) {
        line((ok ? L"  ok   " : L"  FAIL ") + what);
        if (!ok) ++failures;
    }
    int failures = 0;

private:
    HANDLE out_ = INVALID_HANDLE_VALUE;
    bool owned_ = false;
};

bool key_exists(const std::wstring& subkey) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    RegCloseKey(key);
    return true;
}

bool has_style(HWND window, LONG_PTR style) { return (GetWindowLongPtrW(window, GWL_STYLE) & style) != 0; }

// What the Tab key visits, from the first control round to it again.
std::vector<HWND> tab_cycle(HWND dialog) {
    std::vector<HWND> order;
    const HWND first = GetNextDlgTabItem(dialog, nullptr, FALSE);
    for (HWND h = first; h && order.size() < 64;) {
        order.push_back(h);
        h = GetNextDlgTabItem(dialog, h, FALSE);
        if (h == first) break;
    }
    return order;
}

// The enabled ones of `ids` (each in the main dialog or in `page`), in that order.
std::vector<HWND> enabled_controls(HWND dialog, HWND page, std::initializer_list<int> ids) {
    std::vector<HWND> controls;
    for (const int id : ids) {
        HWND control = GetDlgItem(dialog, id);
        if (!control) control = GetDlgItem(page, id);
        if (control && IsWindowEnabled(control)) controls.push_back(control);
    }
    return controls;
}

std::wstring control_ids(const std::vector<HWND>& controls) {
    std::wstring ids;
    for (const HWND control : controls) ids += L" " + std::to_wstring(GetDlgCtrlID(control));
    return ids;
}

// A Ctrl(+Shift)+key press as the modal loop hands it to the message filter, with this thread's key state set to match
// (SetKeyboardState changes this thread's state only): Ctrl, and Shift when asked, down and nothing else, whatever the
// real keyboard holds meanwhile (a user typing while the suite runs once made the filter see Ctrl+Alt+Tab). The state
// as it was comes back afterwards.
void press_with_ctrl(HWND target, WPARAM key, bool shift) {
    BYTE saved[256] = {};
    GetKeyboardState(saved);
    BYTE keys[256] = {};
    keys[VK_CONTROL] = keys[VK_LCONTROL] = 0x80;
    keys[VK_SHIFT] = keys[VK_LSHIFT] = shift ? 0x80 : 0;
    SetKeyboardState(keys);
    MSG message{};
    message.hwnd = target;
    message.message = WM_KEYDOWN;
    message.wParam = key;
    CallMsgFilterW(&message, MSGF_DIALOGBOX);
    SetKeyboardState(saved);
}

void click(HWND dialog, int id) { SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), 0); }

bool has_replacement(const std::wstring& lexicon, const Replacement& wanted) {
    TextRules rules;
    std::string error;
    return load_lexicon(lexicon, rules, error) && std::find(rules.replacements.begin(), rules.replacements.end(), wanted) != rules.replacements.end();
}

bool same_text(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// True when deleting `key` (RegDeleteTreeW under HKCU) would take the user's own settings with it: kUserSettingsKey
// itself or a key above it, HKCU itself (an empty key) included.
bool holds_user_settings(std::wstring key) {
    while (!key.empty() && key.back() == L'\\') key.pop_back();
    while (!key.empty() && key.front() == L'\\') key.erase(0, 1);
    const std::wstring user = kUserSettingsKey;
    return key.size() <= user.size() && same_text(key, user.substr(0, key.size())) &&
           (key.empty() || key.size() == user.size() || user[key.size()] == L'\\');
}

// `path` made absolute, with its . and .. parts and forward slashes resolved (as given when that fails).
std::wstring full_path(const std::wstring& path) {
    const DWORD size = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (size == 0) return path;
    std::wstring full(size, L'\0');
    const DWORD length = GetFullPathNameW(path.c_str(), size, full.data(), nullptr);
    if (length == 0 || length >= size) return path;
    full.resize(length);
    return full;
}

// This thread's messages for `ms` milliseconds: what the windows post meanwhile (a voice check's result) is handled.
void pump(DWORD ms) {
    const ULONGLONG until = GetTickCount64() + ms;
    for (ULONGLONG now = GetTickCount64(); now < until; now = GetTickCount64()) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(until - now), QS_ALLINPUT);
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
}

// A pipe of that name exists (WaitNamedPipe connects to nothing).
bool pipe_exists(const std::wstring& name) { return WaitNamedPipeW(name.c_str(), 1) || GetLastError() != ERROR_FILE_NOT_FOUND; }

// The voice check as the window runs it, when it opens and on Speak, with a model folder that holds no voice catalogue
// and an active voice that is not there: the catalogue comes first, so the status line says what is wrong and no host is
// started.
void check_missing_voice(HINSTANCE instance, const DialogContext& ctx, SelfTestLog& t) {
    constexpr wchar_t kMissing[] = L"selftest_no_such_voice";
    DialogContext missing = ctx;   // the voice check on, as in the real window
    missing.model_dir = join_path(parent_directory(ctx.lexicon_path), L"no model");
    missing.test_pipe = L"\\\\.\\pipe\\KokoroTTS.selftest-missing." + std::to_wstring(GetCurrentProcessId());
    ensure_directory(missing.model_dir);
    UserSettings stored;
    stored.active_voice = kMissing;
    save_user_settings(stored, ctx.settings_key.c_str());
    const HWND dlg = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, MainDialogProc, reinterpret_cast<LPARAM>(&missing));
    t.check(dlg != nullptr, L"a window on a model folder without a catalogue is created");
    if (!dlg) return;
    const auto* d = reinterpret_cast<const MainDialog*>(GetWindowLongPtrW(dlg, DWLP_USER));
    pump(1000);   // a voice check's result would arrive meanwhile
    const std::wstring opened = window_text(GetDlgItem(dlg, IDC_STATUS));
    SetDlgItemTextW(dlg, IDC_TEST_TEXT, L"Hello.");
    click(dlg, IDC_SPEAK);
    pump(500);
    const std::wstring spoken = window_text(GetDlgItem(dlg, IDC_STATUS));
    t.check(opened.starts_with(L"No voices found"),
            L"no voice catalogue and a missing active voice: the status line says so when the window opens (" + opened + L")");
    t.check(spoken.starts_with(L"No voices found"), L"and again on Speak (" + spoken + L")");
    t.check(d && d->checks_started() == 0 && !pipe_exists(missing.test_pipe), L"no voice host is started without a catalogue");
    DestroyWindow(dlg);
    RemoveDirectoryW(missing.model_dir.c_str());
}

// What a screen reader reads through MSAA for `child` of `window` (CHILDID_SELF: the window itself).
std::wstring msaa_name(HWND window, long child) {
    IAccessible* accessible = nullptr;
    if (FAILED(AccessibleObjectFromWindow(window, static_cast<DWORD>(OBJID_CLIENT), IID_PPV_ARGS(&accessible)))) return {};
    VARIANT id;
    VariantInit(&id);
    id.vt = VT_I4;
    id.lVal = child;
    BSTR name = nullptr;
    std::wstring result;
    if (SUCCEEDED(accessible->get_accName(id, &name)) && name) result = name;
    SysFreeString(name);
    accessible->Release();
    return result;
}

COLORREF brush_color(INT_PTR brush) {
    LOGBRUSH info{};
    return GetObjectW(reinterpret_cast<HBRUSH>(brush), sizeof info, &info) == sizeof info ? info.lbColor : CLR_INVALID;
}

// A page's background as a control under it gets it from DrawThemeParentBackground (a push button's edges):
// WM_ERASEBKGND and WM_PRINTCLIENT into a memory DC; the colour of a pixel near the top left.
COLORREF printed_background(HWND page) {
    const HDC screen = GetDC(nullptr);
    const HDC dc = CreateCompatibleDC(screen);
    const HBITMAP bitmap = CreateCompatibleBitmap(screen, 16, 16);
    const HGDIOBJ old = SelectObject(dc, bitmap);
    SendMessageW(page, WM_ERASEBKGND, reinterpret_cast<WPARAM>(dc), 0);
    SendMessageW(page, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
    const COLORREF color = GetPixel(dc, 4, 4);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return color;
}

// What a dialog's background is painted with: its WM_CTLCOLORDLG brush, a solid colour or (a page's tab texture) a
// pattern. {style, colour of a solid brush}.
std::pair<UINT, COLORREF> background_of(HWND dialog) {
    const HDC dc = GetDC(dialog);
    const auto brush = SendMessageW(dialog, WM_CTLCOLORDLG, reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(dialog));
    ReleaseDC(dialog, dc);
    LOGBRUSH info{};
    if (!brush || GetObjectW(reinterpret_cast<HBRUSH>(brush), sizeof info, &info) != sizeof info) return {BS_NULL, CLR_INVALID};
    return {info.lbStyle, info.lbStyle == BS_SOLID ? info.lbColor : CLR_INVALID};
}

// A window's client area and its children as WM_PRINT draws them, the window hidden or not, into a top-down 32-bit
// bitmap the size of the window (WM_PRINT puts the client area where it lies in the window, also without the frame):
// how the self-test sees what the theme's painters paint. Coordinates are the window's, from its top left corner.
class Capture {
public:
    explicit Capture(HWND window) {
        GetWindowRect(window, &frame_);
        width_ = frame_.right - frame_.left;
        height_ = frame_.bottom - frame_.top;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof info.bmiHeader;
        info.bmiHeader.biWidth = width_;
        info.bmiHeader.biHeight = -height_;   // top-down: row 0 first
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        const HDC screen = GetDC(nullptr);
        dc_ = CreateCompatibleDC(screen);
        void* bits = nullptr;
        bitmap_ = width_ > 0 && height_ > 0 ? CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
        ReleaseDC(nullptr, screen);
        if (!dc_ || !bitmap_) return;
        old_ = SelectObject(dc_, bitmap_);
        SendMessageW(window, WM_PRINT, reinterpret_cast<WPARAM>(dc_), PRF_CLIENT | PRF_CHILDREN | PRF_ERASEBKGND);
        GdiFlush();
        bits_ = static_cast<const DWORD*>(bits);
    }
    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;
    ~Capture() {
        if (old_) SelectObject(dc_, old_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc_) DeleteDC(dc_);
    }
    // The colour at (x, y); CLR_INVALID outside the bitmap.
    COLORREF at(int x, int y) const {
        if (!bits_ || x < 0 || y < 0 || x >= width_ || y >= height_) return CLR_INVALID;
        const DWORD pixel = bits_[static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x)];
        return RGB((pixel >> 16) & 0xFF, (pixel >> 8) & 0xFF, pixel & 0xFF);
    }
    // Where a control of the window lies in the bitmap.
    RECT rect_of(HWND control) const {
        RECT rect{};
        GetWindowRect(control, &rect);
        OffsetRect(&rect, -frame_.left, -frame_.top);
        return rect;
    }
    // How many pixels of `area` have exactly `color`.
    int count(const RECT& area, COLORREF color) const {
        int n = 0;
        for (int y = area.top; y < area.bottom; ++y)
            for (int x = area.left; x < area.right; ++x) n += at(x, y) == color ? 1 : 0;
        return n;
    }
    // The first column of `area` holding a pixel that `ink` accepts, counted from area.left; -1 when there is none.
    template <typename Ink>
    int first_ink(const RECT& area, Ink ink) const {
        for (int x = area.left; x < area.right; ++x)
            for (int y = area.top; y < area.bottom; ++y)
                if (const COLORREF c = at(x, y); c != CLR_INVALID && ink(c)) return x - area.left;
        return -1;
    }

private:
    RECT frame_{};   // the window's rectangle on the screen
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ old_ = nullptr;
    const DWORD* bits_ = nullptr;
    int width_ = 0, height_ = 0;
};

int brightest(COLORREF c) { return std::max({GetRValue(c), GetGValue(c), GetBValue(c)}); }
int darkest(COLORREF c) { return std::min({GetRValue(c), GetGValue(c), GetBValue(c)}); }

// Where a group box's caption starts, in pixels from the box's left edge: the first column of the caption's rows that
// holds text, light text on the dark window (dark = true), dark text on the light one. The frame lines are not text
// (#3C3C3C in the dark window, light grey in the light one) and the left one is skipped.
int caption_offset(const Capture& shot, HWND box, bool dark) {
    RECT area = shot.rect_of(box);
    const HDC dc = GetDC(box);
    const HGDIOBJ old = SelectObject(dc, reinterpret_cast<HGDIOBJ>(SendMessageW(box, WM_GETFONT, 0, 0)));
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    SelectObject(dc, old);
    ReleaseDC(box, dc);
    area.bottom = area.top + metrics.tmHeight;
    const int offset = shot.first_ink({area.left + 1, area.top, area.right, area.bottom},
                                      [dark](COLORREF c) { return dark ? brightest(c) >= 0x90 : darkest(c) <= 0x70; });
    return offset < 0 ? -1 : offset + 1;
}

// A DC that WM_PRINTCLIENT hands a control comes back as it went in: the painters leave its text colour, background
// colour and mode alone.
bool keeps_dc(HWND control) {
    const HDC screen = GetDC(nullptr);
    const HDC dc = CreateCompatibleDC(screen);
    const HBITMAP bitmap = CreateCompatibleBitmap(screen, 400, 100);
    ReleaseDC(nullptr, screen);
    const HGDIOBJ old = SelectObject(dc, bitmap);
    SetTextColor(dc, RGB(1, 2, 3));
    SetBkColor(dc, RGB(4, 5, 6));
    SetBkMode(dc, OPAQUE);
    SendMessageW(control, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
    const bool same = GetTextColor(dc) == RGB(1, 2, 3) && GetBkColor(dc) == RGB(4, 5, 6) && GetBkMode(dc) == OPAQUE;
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    return same;
}

// The access key a control's text gives it ("Appl&y": Y), upper case; 0 when it has none ("&&" is an ampersand).
wchar_t access_key(HWND control) {
    const std::wstring text = window_text(control);
    for (size_t i = 0; i + 1 < text.size(); ++i) {
        if (text[i] != L'&') continue;
        const wchar_t key = text[++i];
        if (key != L'&') return key >= L'a' && key <= L'z' ? static_cast<wchar_t>(key - L'a' + L'A') : key;
    }
    return 0;
}

// How many controls of the window around the tabs and of `page` have access key `key`.
int controls_with_key(HWND dialog, HWND page, wchar_t key) {
    int same = 0;
    for (const HWND parent : {dialog, page})
        for (HWND child = GetWindow(parent, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
            if (access_key(child) == key) ++same;
    return same;
}

// A check line's tail naming the parts that failed: " (failed: a, b)"; empty when all of them hold.
std::wstring failed_parts(std::initializer_list<std::pair<bool, const wchar_t*>> parts) {
    std::wstring failed;
    for (const auto& [ok, what] : parts)
        if (!ok) failed += std::wstring(failed.empty() ? L" (failed: " : L", ") + what;
    return failed.empty() ? failed : failed + L")";
}

// How much of a control's client width its text leaves over on one line, in its own font, the access keys' ampersands
// left out, after `lead` pixels at 96 DPI (a check box's box and the gap after it); negative when the text is clipped.
int room_left(HWND control, int lead) {
    std::wstring text = window_text(control);
    std::erase(text, L'&');
    const HDC dc = GetDC(control);
    const HGDIOBJ old = SelectObject(dc, reinterpret_cast<HGDIOBJ>(SendMessageW(control, WM_GETFONT, 0, 0)));
    SIZE size{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
    SelectObject(dc, old);
    ReleaseDC(control, dc);
    RECT client{};
    GetClientRect(control, &client);
    return client.right - MulDiv(lead, static_cast<int>(GetDpiForWindow(control)), 96) - size.cx;
}

// Where a control lies in `page`'s client area.
RECT rect_in(HWND page, HWND control) {
    RECT rect{};
    GetWindowRect(control, &rect);
    MapWindowPoints(HWND_DESKTOP, page, reinterpret_cast<POINT*>(&rect), 2);
    return rect;
}

// The name the catalogue in `model_dir` gives the voice `id`; empty when it is not there.
std::wstring voice_name_in(const std::wstring& model_dir, const std::wstring& id) {
    VoiceCatalogue c;
    std::string error;
    if (!load_voice_catalogue(catalogue_path(model_dir), c, error)) return {};
    const VoiceInfo* v = c.find(id);
    return v ? v->name : std::wstring();
}

// The number of voices in the catalogue in `model_dir`; 0 when it cannot be read.
size_t catalogue_size(const std::wstring& model_dir) {
    VoiceCatalogue c;
    std::string error;
    return load_voice_catalogue(catalogue_path(model_dir), c, error) ? c.voices.size() : 0;
}

// The first column of a report-view list's row; empty for no row.
std::wstring row_text(HWND list, int row) {
    if (row < 0) return {};
    wchar_t text[512] = {};
    ListView_GetItemText(list, row, 0, text, static_cast<int>(std::size(text)));
    return text;
}

// The first row whose first column is `text`; -1 when there is none.
int row_with_text(HWND list, const std::wstring& text) {
    const int rows = ListView_GetItemCount(list);
    for (int i = 0; i < rows; ++i)
        if (row_text(list, i) == text) return i;
    return -1;
}

// This thread's messages until `done` holds, `ms` milliseconds at most. True when it holds.
template <typename Done>
bool pump_until(Done done, DWORD ms) {
    const ULONGLONG until = GetTickCount64() + ms;
    while (!done()) {
        if (GetTickCount64() >= until) return false;
        pump(50);
    }
    return true;
}

// The Voice page's button row (spec 3.3b), in the hidden window: the five buttons lie inside the page and their
// labels fit on one line; Test voice (T), Add voice (A), Remove voice (R) and Refresh (H) have access keys no other control of the page or of the
// window around the tabs has; the Volume boost's Reset has none and the speed's Reset keeps E.
void check_button_rows(HWND dlg, HWND page, SelfTestLog& t) {
    const int ids[] = {IDC_USE_VOICE, IDC_TEST_VOICE, IDC_ADD_VOICE, IDC_REMOVE_VOICE, IDC_REFRESH};
    RECT area{};
    GetClientRect(page, &area);
    std::wstring outside, clipped, spare;
    for (const int id : ids) {
        const HWND button = GetDlgItem(page, id);
        if (!button) {
            outside += (outside.empty() ? L"" : L", ") + std::wstring(L"control ") + std::to_wstring(id) + L" missing";
            continue;
        }
        std::wstring label = window_text(button);
        std::erase(label, L'&');
        const RECT r = rect_in(page, button);
        if (r.left < area.left || r.top < area.top || r.right > area.right || r.bottom > area.bottom) outside += (outside.empty() ? L"" : L", ") + label;
        const int room = room_left(button, 0);
        if (room < 0) clipped += (clipped.empty() ? L"" : L", ") + label + L" (" + std::to_wstring(room) + L" px)";
        spare += (spare.empty() ? L"" : L", ") + std::to_wstring(room);
    }
    t.check(outside.empty() && clipped.empty(), L"the Voice page's button row: all five buttons inside the page, every label on one line (" + spare +
                                                     L" px to spare)" +
                                                     failed_parts({{outside.empty(), (L"outside: " + outside).c_str()}, {clipped.empty(), (L"clipped: " + clipped).c_str()}}));
    const std::pair<int, wchar_t> owners[] = {{IDC_TEST_VOICE, L'T'}, {IDC_ADD_VOICE, L'A'}, {IDC_REMOVE_VOICE, L'R'}, {IDC_REFRESH, L'H'}};
    std::wstring shared;
    for (const auto& [id, key] : owners)
        if (access_key(GetDlgItem(page, id)) != key || controls_with_key(dlg, page, key) != 1) shared += (shared.empty() ? L"Alt+" : L", Alt+") + std::wstring(1, key);
    const bool boost_none = access_key(GetDlgItem(page, IDC_BOOST_RESET)) == 0;
    const bool speed_e = access_key(GetDlgItem(page, IDC_SPEED_RESET)) == L'E';
    t.check(shared.empty() && boost_none && speed_e,
            L"the buttons' access keys are their own: Alt+T Test voice, Alt+A Add voice, Alt+R Remove voice, Alt+H Refresh; "
            L"the Volume boost's Reset has none, the speed's Reset keeps Alt+E" +
                failed_parts({{shared.empty(), (L"not their own: " + shared).c_str()}, {boost_none, L"boost Reset"}, {speed_e, L"speed Reset"}}));
}

// Stops the self-test's own host: KokoroSapiHost.exe --shutdown on the private pipe (hidden, waited for at most 5 s),
// then up to 2 s for its pipe to go. True when the pipe is gone. Run also when the pipe was never seen (a host that
// may still be starting), though the caller's check then fails.
bool shut_down_test_host(const std::wstring& host, const std::wstring& pipe) {
    std::wstring command = L"\"" + host + L"\" --shutdown --pipe \"" + pipe + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return pump_until([&pipe] { return !pipe_exists(pipe); }, 2000);
}

// The Voice tab with its hosts (spec 3.3b), in a window whose voice check is on and whose hosts listen on a private
// pipe (DialogContext::test_pipe, 20 s idle): never the user's own host pipe, which the engine (NVDA included) uses
// meanwhile. The voice check says "Voice ready: <name>."; Test voice speaks "Hello." to the end (samples counted, not
// played: the machine may have no sound device); the host listens on the private pipe and no host of ours took the
// user's real one; the main dialog's Stop ends a running test at once and the tester can test again; Refresh keeps the
// selection and the "(active)" marker; an empty or blank sentence starts nothing. The private host is shut down on
// every path, and the check passes only when its pipe was there and is gone.
void check_voice_tab(HINSTANCE instance, const DialogContext& ctx, SelfTestLog& t) {
    const std::wstring host = join_path(join_path(ctx.install_dir, L"bin"), L"KokoroSapiHost.exe");
    if (!file_exists(host) || !file_exists(catalogue_path(ctx.model_dir))) {
        t.check(false, L"the voice tab checks need the staged host at " + host + L" and a voice catalogue in " + ctx.model_dir +
                           L" (python build.py stage)");
        return;
    }
    delete_user_settings(ctx.settings_key.c_str());   // check_missing_voice stored a voice that is not there
    DialogContext live = ctx;
    live.check_voice = true;
    live.test_pipe = L"\\\\.\\pipe\\KokoroTTS.selftest." + std::to_wstring(GetCurrentProcessId());
    live.test_idle_seconds = 20;
    VoiceCatalogue catalogue;
    std::string catalogue_error;
    load_voice_catalogue(catalogue_path(ctx.model_dir), catalogue, catalogue_error);
    const size_t installed = catalogue.voices.size();
    // The voice the window will make active (no stored settings: the default voice, else the catalogue's), and whether
    // the user's real host pipe exists before the window starts anything (it may: the installed engine, NVDA included).
    std::wstring expected_id = ctx.default_voice;
    if (!catalogue.find(expected_id)) expected_id = catalogue.default_voice;
    const std::wstring real_pipe = host_pipe_name();
    const bool real_before = pipe_exists(real_pipe);
    const HWND dlg = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, MainDialogProc, reinterpret_cast<LPARAM>(&live));
    const auto* d = dlg ? reinterpret_cast<const MainDialog*>(GetWindowLongPtrW(dlg, DWLP_USER)) : nullptr;
    const std::wstring voice_id = d ? d->voice.active_id() : expected_id;
    [&] {   // the checks; every way out of them leads to the shutdown below
        t.check(d != nullptr, L"the voice tab: a window with the voice check on the self-test's own pipe is created");
        if (!d) return;
        const HWND page = d->voice.hwnd(), status = GetDlgItem(dlg, IDC_STATUS), list = GetDlgItem(page, IDC_VOICE_LIST);
        const std::wstring name = voice_name_in(ctx.model_dir, voice_id);
        pump_until([status] {
            const std::wstring line = window_text(status);
            return line.starts_with(L"Voice ready") || line.starts_with(L"The voice could not start");
        }, 40000);
        const std::wstring ready = window_text(status);
        t.check(!name.empty() && ready == L"Voice ready: " + name + L".", L"the voice check, its host on the self-test's own pipe: \"" + ready + L"\"");
        const bool private_up = pipe_exists(live.test_pipe);
        const bool real_same = same_text(voice_id, expected_id) && pipe_exists(real_pipe) == real_before;
        t.check(private_up && real_same, L"the self-test's host listens on " + live.test_pipe + L"; the user's real host pipe is as it was before the window (" +
                                             (real_before ? L"there" : L"absent") + L")" +
                                             failed_parts({{private_up, L"private pipe"}, {real_same, L"real pipe"}}));

        SetDlgItemTextW(dlg, IDC_TEST_TEXT, L"Hello.");
        click(page, IDC_TEST_VOICE);
        const std::wstring testing = window_text(status);
        t.check(testing == L"Testing " + name + L"...", L"Test voice starts: \"" + testing + L"\"");
        pump_until([status, &testing] { return window_text(status) != testing; }, 40000);
        const std::wstring tested = window_text(status);
        const size_t samples = d->voice.last_test_samples();
        t.check(tested == L"Test of " + name + L" finished." && samples > 0,
                L"Test voice speaks \"Hello.\" to the end through the host (" + std::to_wstring(samples) + L" samples counted): \"" + tested + L"\"");

        // A voice of another language: selecting its row puts its language's sample sentence in the Test group (the
        // English one was there), and Test voice speaks it with that voice through the same host. Spanish, and Hindi
        // for a script that is not Latin. The active voice's row is selected again after.
        for (const char* language : {"es-ES", "hi-IN"}) {
            const auto& rows = d->voice.voices();
            const auto it = std::find_if(rows.begin(), rows.end(), [language](const ListedVoice& v) { return v.info.language == language; });
            if (it == rows.end()) {
                t.check(false, L"Test voice in another language: the catalogue has a voice for " + to_utf16(language));
                continue;
            }
            const int row = static_cast<int>(it - rows.begin());
            const std::wstring other = it->info.name;
            SetDlgItemTextW(dlg, IDC_TEST_TEXT, sample_sentence("en-US").c_str());
            ListView_SetItemState(list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            const std::wstring offered = window_text(GetDlgItem(dlg, IDC_TEST_TEXT));
            const bool sample_ok = offered == sample_sentence(language) && offered != sample_sentence("en-US");
            click(page, IDC_TEST_VOICE);
            const std::wstring started = window_text(status);
            pump_until([status, &started] { return window_text(status) != started; }, 40000);
            const std::wstring done = window_text(status);
            const size_t counted = d->voice.last_test_samples();
            const bool spoke = started == L"Testing " + other + L"..." && done == L"Test of " + other + L" finished." && counted > samples / 4;
            t.check(sample_ok && spoke, L"Test voice in " + to_utf16(language) + L": selecting " + other + L" offers \"" + offered + L"\", which it speaks to the end (" +
                                            std::to_wstring(counted) + L" samples): \"" + done + L"\"" +
                                            failed_parts({{sample_ok, L"sample sentence"}, {spoke, L"spoken"}}));
        }
        const int active_row = row_with_text(list, name + L" (active)");
        if (active_row >= 0) ListView_SetItemState(list, active_row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        t.check(window_text(GetDlgItem(dlg, IDC_TEST_TEXT)) == sample_sentence("en-US"),
                L"the active (English) voice selected again offers the English sample sentence again");

        // Still speaking when Stop comes, however fast the host: the audio is counted, not played, so a test lasts only
        // as long as the synthesis, and six sentences took 300 ms once the 1.5 host got faster. 400 sentences of ten
        // words (about 20,000 characters; the tester sends one SYNTH per sentence, so no request limit applies) keep
        // this machine's host busy for about 30 s; a host 50 times faster would still be busy when Stop comes.
        std::wstring long_text;
        for (int i = 1; i <= 400; ++i) long_text += L"This is sentence number " + std::to_wstring(i) + L" of a rather long test. ";
        SetDlgItemTextW(dlg, IDC_TEST_TEXT, long_text.c_str());
        const bool whole = window_text(GetDlgItem(dlg, IDC_TEST_TEXT)) == long_text;   // no edit limit cut it short
        const ULONGLONG test_at = GetTickCount64();
        click(page, IDC_TEST_VOICE);
        pump(300);   // the worker connects and the host is into the text: Stop ends a synthesis, not a connect
        const bool was_running = d->voice.test_running();
        const ULONGLONG stop_at = GetTickCount64();
        click(dlg, IDC_STOP);   // the main dialog's Stop
        const ULONGLONG stop_ms = GetTickCount64() - stop_at;
        const std::wstring stopped = window_text(status);
        const bool ended = !d->voice.test_running();
        pump(1500);
        const std::wstring later = window_text(status);
        SetDlgItemTextW(dlg, IDC_TEST_TEXT, L"Hello.");
        click(page, IDC_TEST_VOICE);
        const std::wstring again = window_text(status);
        pump_until([status, &again] { return window_text(status) != again; }, 40000);
        const std::wstring retested = window_text(status);
        // At once: Stop joins the worker, so a Stop that did not abort it would hang here until the text was done.
        const bool stop_ok = whole && was_running && stopped == L"Test stopped." && ended && stop_ms <= 1000;
        const bool stale_ok = later == L"Test stopped.";
        const bool reuse_ok = retested == L"Test of " + name + L" finished.";
        t.check(stop_ok && stale_ok && reuse_ok, L"Stop during a test (" + std::to_wstring(stop_at - test_at) + L" ms into it, Stop took " +
                                                     std::to_wstring(stop_ms) + L" ms): \"" + stopped + L"\" at once, still \"" + later +
                                                     L"\" 1.5 s later; then \"" + retested + L"\"" +
                                                     failed_parts({{whole, L"text cut short"}, {was_running, L"already over"}, {stop_ok, L"stop"},
                                                                   {stale_ok, L"stale done message"}, {reuse_ok, L"test again"}}));

        const int before = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        const std::wstring selected = row_text(list, before);
        click(page, IDC_REFRESH);
        const std::wstring refreshed = window_text(status);
        const std::wstring expected = installed == 1 ? std::wstring(L"1 voice installed.") : std::to_wstring(installed) + L" voices installed.";
        const int after = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        const bool same_row = before >= 0 && after == before && row_text(list, after) == selected;
        const bool marked = row_with_text(list, name + L" (active)") >= 0;
        t.check(refreshed == expected && same_row && marked, L"Refresh: \"" + refreshed + L"\", the same row selected, the (active) marker still there" +
                                                                 failed_parts({{refreshed == expected, L"status"}, {same_row, L"selection"}, {marked, L"marker"}}));

        for (const wchar_t* blank : {L"", L"   "}) {
            SetDlgItemTextW(dlg, IDC_TEST_TEXT, blank);
            const size_t samples_before = d->voice.last_test_samples();
            click(page, IDC_TEST_VOICE);
            const std::wstring refused = window_text(status);
            const bool idle_now = !d->voice.test_running();
            pump(200);
            const bool idle_later = !d->voice.test_running() && d->voice.last_test_samples() == samples_before;
            t.check(refused == L"Type a sentence to speak first." && idle_now && idle_later,
                    std::wstring(blank[0] ? L"Test voice with a sentence of spaces" : L"Test voice with no sentence") + L" asks for one and starts nothing: \"" +
                        refused + L"\"" + failed_parts({{idle_now, L"running at once"}, {idle_later, L"running later"}}));
        }
    }();
    if (dlg) DestroyWindow(dlg);   // ends a test or a check that still runs
    const bool existed = pump_until([&live] { return pipe_exists(live.test_pipe); }, 2000);   // a host still starting is caught too
    const bool gone = shut_down_test_host(host, live.test_pipe);
    t.check(existed && gone, L"the self-test's own host is shut down: " + live.test_pipe + L" was there and is gone" +
                                 failed_parts({{existed, L"never there"}, {gone, L"still there"}}));
}

// A report-view list's cell; empty for none.
std::wstring cell_text(HWND list, int row, int column) {
    wchar_t text[512] = {};
    ListView_GetItemText(list, row, column, text, static_cast<int>(std::size(text)));
    return text;
}

// The voices list (spec 3.3): a row per catalogue voice with its name, language, gender and grade (an em dash for
// none) under the headings Voice, Language, Gender, Quality; sorted by language at first, each language's voices
// together, the Language heading's arrow up; a click on Quality sorts best grade first, a second click the other way
// round, a click on Language back, the selection on the same voice throughout; and Use selected voice on another
// language's voice makes that one active: its row says so, the old one no longer does, the line above the list names it
// and Apply is enabled; the old voice made active again leaves nothing to apply.
void check_voice_list(HWND dlg, VoicePage& voice, const DialogContext& ctx, SelfTestLog& t) {
    const HWND page = voice.hwnd(), list = GetDlgItem(page, IDC_VOICE_LIST), header = ListView_GetHeader(list);
    const auto& rows = voice.voices();
    const int count = ListView_GetItemCount(list);
    bool cells = count == static_cast<int>(rows.size()) && count == static_cast<int>(catalogue_size(ctx.model_dir)) && count > 0;
    int dashes = 0, ungraded = 0;
    for (int i = 0; cells && i < count; ++i) {
        const ListedVoice& v = rows[static_cast<size_t>(i)];
        const std::wstring first = cell_text(list, i, 0);
        cells = (first == v.info.name || first == v.info.name + L" (active)") && cell_text(list, i, 1) == v.language_label &&
                cell_text(list, i, 2) == v.gender_label && cell_text(list, i, 3) == (v.info.added() ? L"Added" : v.info.grade.empty() ? L"\u2014" : to_utf16(v.info.grade));
        dashes += cell_text(list, i, 3) == L"\u2014";
        ungraded += v.info.grade.empty() && !v.info.added();
    }
    std::wstring titles;
    for (int c = 0; c < Header_GetItemCount(header); ++c) {
        wchar_t title[64] = {};
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT;
        column.pszText = title;
        column.cchTextMax = static_cast<int>(std::size(title));
        ListView_GetColumn(list, c, &column);
        titles += (titles.empty() ? L"" : L", ") + std::wstring(title);
    }
    const auto arrow = [header](int column) {
        HDITEMW item{};
        item.mask = HDI_FORMAT;
        Header_GetItem(header, column, &item);
        return item.fmt & (HDF_SORTUP | HDF_SORTDOWN);
    };
    // Each language's rows together: a language seen before the row above's comes back nowhere later.
    std::vector<std::wstring> runs;
    for (int i = 0; i < count; ++i)
        if (runs.empty() || runs.back() != cell_text(list, i, 1)) runs.push_back(cell_text(list, i, 1));
    std::vector<std::wstring> distinct = runs;
    std::sort(distinct.begin(), distinct.end());
    const bool grouped = std::adjacent_find(distinct.begin(), distinct.end()) == distinct.end() && arrow(1) == HDF_SORTUP;
    t.check(cells && titles == L"Voice, Language, Gender, Quality" && grouped && dashes == ungraded,
            L"the voices list: " + std::to_wstring(count) + L" rows, one per catalogue voice, columns " + titles + L", " +
                std::to_wstring(runs.size()) + L" languages each in one run (sorted by Language, its arrow up), " + std::to_wstring(dashes) +
                L" ungraded voices shown with an em dash" +
                failed_parts({{cells, L"cells"}, {titles == L"Voice, Language, Gender, Quality", L"columns"}, {grouped, L"grouped"}, {dashes == ungraded, L"dashes"}}));

    // Remove voice is there for a voice the user added, and for no other.
    const int was = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    bool removable = true;
    for (int i = 0; i < count; ++i) {
        ListView_SetItemState(list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        removable = removable && (IsWindowEnabled(GetDlgItem(page, IDC_REMOVE_VOICE)) != FALSE) == rows[static_cast<size_t>(i)].info.added();
    }
    ListView_SetItemState(list, was, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    t.check(removable && IsWindowEnabled(GetDlgItem(page, IDC_ADD_VOICE)), L"Add voice is enabled, Remove voice only on a voice the user added");

    const auto click_column = [page, list](int column) {
        NMLISTVIEW click{};
        click.hdr.hwndFrom = list;
        click.hdr.idFrom = IDC_VOICE_LIST;
        click.hdr.code = LVN_COLUMNCLICK;
        click.iItem = -1;
        click.iSubItem = column;
        SendMessageW(page, WM_NOTIFY, IDC_VOICE_LIST, reinterpret_cast<LPARAM>(&click));
    };
    const auto selected_id = [&voice, list] {
        const int row = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        return row >= 0 && static_cast<size_t>(row) < voice.voices().size() ? voice.voices()[static_cast<size_t>(row)].info.id : std::wstring();
    };
    const std::wstring before = selected_id();
    const std::wstring first_before = cell_text(list, 0, 0);
    click_column(3);
    const std::wstring best = cell_text(list, 0, 3), worst = cell_text(list, count - 1, 3);
    const bool by_quality = arrow(3) == HDF_SORTUP && arrow(1) == 0 && best == L"A" && (ungraded == 0 || worst == L"\u2014") && selected_id() == before;
    click_column(3);
    const bool reversed = arrow(3) == HDF_SORTDOWN && cell_text(list, count - 1, 3) == L"A" && selected_id() == before;
    click_column(1);
    const bool back = arrow(1) == HDF_SORTUP && cell_text(list, 0, 0) == first_before && selected_id() == before &&
                      row_with_text(list, voice.active_name() + L" (active)") >= 0;
    t.check(by_quality && reversed && back, L"the voices list sorts by a click on a heading: Quality best first (" + best + L" to " + worst +
                                                L"), again the other way round, Language back to the first order; the selection stays on its voice" +
                                                failed_parts({{by_quality, L"by quality"}, {reversed, L"reversed"}, {back, L"back"}}));

    const std::wstring old_id = voice.active_id(), old_name = voice.active_name();
    const auto french = std::find_if(rows.begin(), rows.end(), [](const ListedVoice& v) { return v.info.language == "fr-FR"; });
    if (french == rows.end()) {
        t.check(false, L"switching the active voice: the catalogue has a French voice");
        return;
    }
    const int row = static_cast<int>(french - rows.begin());
    const std::wstring name = french->info.name, label = french->language_label;
    ListView_SetItemState(list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    click(page, IDC_USE_VOICE);
    const std::wstring line = window_text(GetDlgItem(page, IDC_ACTIVE_VOICE));
    const bool switched = voice.active_id() == french->info.id && cell_text(list, row, 0) == name + L" (active)" &&
                          row_with_text(list, old_name + L" (active)") < 0 && row_with_text(list, old_name) >= 0 &&
                          line == L"Active voice: " + name + L", " + label && IsWindowEnabled(GetDlgItem(dlg, IDC_APPLY));
    const int old_row = row_with_text(list, old_name);
    if (old_row >= 0) ListView_SetItemState(list, old_row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    click(page, IDC_USE_VOICE);
    const bool restored = voice.active_id() == old_id && !IsWindowEnabled(GetDlgItem(dlg, IDC_APPLY));
    t.check(switched && restored, L"Use selected voice on " + name + L" makes it active: its row says " + name + L" (active), " + old_name +
                                      L"'s no longer does, above the list \"" + line + L"\", Apply enabled; " + old_name +
                                      L" made active again leaves nothing to apply" + failed_parts({{switched, L"switched"}, {restored, L"restored"}}));
}

// A file that holds exactly `bytes` (a lexicon file as 1.1 wrote it, which save_lexicon no longer writes).
bool write_bytes(const std::wstring& path, const std::string& bytes) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size();
    CloseHandle(file);
    return ok;
}

// The Speech text page's symbol-run box (spec 3.4a), in a window opened on a lexicon file that says "symbols": false
// and on no stored settings (check_missing_voice stored a missing voice, which would leave Apply enabled): the box lies
// inside the page, is named for screen readers, has an access key that no other control of the page or of the window
// around the tabs has, shows the file's value, and a click on it enables Apply, which writes it back.
void check_symbols_box(HINSTANCE instance, const DialogContext& ctx, SelfTestLog& t) {
    delete_user_settings(ctx.settings_key.c_str());
    TextRules off;
    off.symbols = false;
    std::string error;
    const bool saved = save_lexicon(ctx.lexicon_path, off, error);
    DialogContext window_ctx = ctx;
    window_ctx.check_voice = false;
    const HWND dlg = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, MainDialogProc, reinterpret_cast<LPARAM>(&window_ctx));
    const auto* d = dlg ? reinterpret_cast<const MainDialog*>(GetWindowLongPtrW(dlg, DWLP_USER)) : nullptr;
    const HWND page = d ? d->text.hwnd() : nullptr;
    const HWND box = page ? GetDlgItem(page, IDC_SYMBOLS) : nullptr;
    if (!saved || !box) {
        t.check(false, L"the symbol-run box: a window on a lexicon file with \"symbols\": false shows it (" + to_utf16(error) + L")");
        if (dlg) DestroyWindow(dlg);
        return;
    }
    RECT area{};
    GetClientRect(page, &area);
    const RECT rect = rect_in(page, box);
    const bool inside = rect.left >= area.left && rect.top >= area.top && rect.right <= area.right && rect.bottom <= area.bottom;
    const std::wstring name = msaa_name(box, CHILDID_SELF);
    const wchar_t key = access_key(box);
    const int same_key = controls_with_key(dlg, page, key);
    const HWND apply = GetDlgItem(dlg, IDC_APPLY);
    const bool shows_off = IsDlgButtonChecked(page, IDC_SYMBOLS) == BST_UNCHECKED && !IsWindowEnabled(apply);
    CheckDlgButton(page, IDC_SYMBOLS, BST_CHECKED);   // what a click does: the box checks itself and tells its page
    click(page, IDC_SYMBOLS);
    const bool enables_apply = IsWindowEnabled(apply) != FALSE;
    click(dlg, IDC_APPLY);
    TextRules back;
    const bool written = load_lexicon(ctx.lexicon_path, back, error) && back.symbols;
    DestroyWindow(dlg);
    const std::wstring failed = failed_parts({
        {inside, L"inside"}, {name == L"Shorten runs of symbols to three characters", L"name"},
        {key != 0 && same_key == 1, L"access key"}, {shows_off, L"shows off"}, {enables_apply, L"enables Apply"}, {written, L"written"}});
    const std::wstring alt = key ? std::wstring(1, key) : std::wstring(L"none");
    t.check(failed.empty(), L"the symbol-run box: inside the Speech text page (bottom " + std::to_wstring(rect.bottom) + L" of " +
                                std::to_wstring(area.bottom) + L" px), named for screen readers (" + name + L"), its own access key (Alt+" +
                                alt + L"), shows \"symbols\": false from the lexicon file, a click enables Apply, Apply writes true" + failed);
}

// The Speech text page's repeated-symbol box (spec 3.4d, 1.6), in windows opened on no stored settings (as
// check_symbols_box). On a lexicon file that says "symbol_repeats": false: the box lies inside the page on the
// symbol-run box's row and to its right, both labels on one line; it is named for screen readers, its access key is
// Alt+P and no other control of the page or of the window around the tabs has it; Tab goes from the symbol-run box to it
// and on to the letter box; it shows unticked with Apply disabled; Space toggles it (a key press as the button takes
// it), which enables Apply, and Apply writes "symbol_repeats": true. A window on a 1.5 file, without the key, shows it
// ticked with Apply disabled.
std::string read_bytes(const std::wstring& path);
void check_symbol_repeats_box(HINSTANCE instance, const DialogContext& ctx, SelfTestLog& t) {
    delete_user_settings(ctx.settings_key.c_str());
    TextRules off;
    off.symbol_repeats = false;
    std::string error;
    const bool saved = save_lexicon(ctx.lexicon_path, off, error);
    DialogContext window_ctx = ctx;
    window_ctx.check_voice = false;
    const auto open = [&] {
        return CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, MainDialogProc, reinterpret_cast<LPARAM>(&window_ctx));
    };
    const auto page_of = [](HWND dialog) {
        const auto* d = dialog ? reinterpret_cast<const MainDialog*>(GetWindowLongPtrW(dialog, DWLP_USER)) : nullptr;
        return d ? d->text.hwnd() : nullptr;
    };
    HWND dlg = open();
    HWND page = page_of(dlg);
    const HWND box = page ? GetDlgItem(page, IDC_SYMBOL_REPEATS) : nullptr;
    const HWND symbols = page ? GetDlgItem(page, IDC_SYMBOLS) : nullptr;
    if (!saved || !box || !symbols) {
        t.check(false, L"the repeated-symbol box: a window on a lexicon file with \"symbol_repeats\": false shows it (" + to_utf16(error) + L")");
        if (dlg) DestroyWindow(dlg);
        return;
    }
    RECT area{};
    GetClientRect(page, &area);
    const RECT rect = rect_in(page, box), left = rect_in(page, symbols);
    const bool inside = rect.left >= area.left && rect.top >= area.top && rect.right <= area.right && rect.bottom <= area.bottom;
    const bool row = rect.top == left.top && rect.bottom == left.bottom && rect.left >= left.right;
    constexpr int kCheckLead = 13 + 4;   // a check box's box and the gap before its text (draw_check_box)
    const int rooms[] = {room_left(symbols, kCheckLead), room_left(box, kCheckLead)};
    const bool fit = rooms[0] >= 0 && rooms[1] >= 0;
    const std::wstring name = msaa_name(box, CHILDID_SELF);
    const wchar_t key = access_key(box);
    const bool own_key = key == L'P' && controls_with_key(dlg, page, key) == 1;
    const bool tab = GetNextDlgTabItem(page, symbols, FALSE) == box && GetNextDlgTabItem(page, box, FALSE) == GetDlgItem(page, IDC_LETTERS);
    const HWND apply = GetDlgItem(dlg, IDC_APPLY);
    const bool shows_off = IsDlgButtonChecked(page, IDC_SYMBOL_REPEATS) == BST_UNCHECKED && !IsWindowEnabled(apply);
    SendMessageW(box, WM_KEYDOWN, VK_SPACE, 0x00390001);           // Space as the button takes it: down, then up
    SendMessageW(box, WM_KEYUP, VK_SPACE, static_cast<LPARAM>(0xC0390001));
    const bool toggled = IsDlgButtonChecked(page, IDC_SYMBOL_REPEATS) == BST_CHECKED;
    if (!toggled) {   // still check what a click does, so one failure does not hide the next
        CheckDlgButton(page, IDC_SYMBOL_REPEATS, BST_CHECKED);
        click(page, IDC_SYMBOL_REPEATS);
    }
    const bool enables_apply = IsWindowEnabled(apply) != FALSE;
    click(dlg, IDC_APPLY);
    TextRules back;
    const bool written = load_lexicon(ctx.lexicon_path, back, error) && back.symbol_repeats &&
                         read_bytes(ctx.lexicon_path).find("\"symbol_repeats\": true") != std::string::npos && !IsWindowEnabled(apply);
    DestroyWindow(dlg);
    const std::wstring alt = key ? std::wstring(1, key) : std::wstring(L"none");
    // The label says its example in words: "**" in it would be said once by the rule it names (1.6d).
    const bool named = name == L"Say a repeated symbol once (two asterisks as one)";
    t.check(inside && row && fit && named && own_key && tab && shows_off && toggled &&
                enables_apply && written,
            L"the repeated-symbol box: inside the Speech text page on the symbol-run box's row, to its right, both labels on one line (" +
                std::to_wstring(rooms[0]) + L" and " + std::to_wstring(rooms[1]) + L" px to spare), named for screen readers (" + name +
                L"), its own access key (Alt+" + alt + L"), after the symbol-run box in the Tab order, shows \"symbol_repeats\": false "
                L"with Apply disabled, Space ticks it and enables Apply, Apply writes true" +
                failed_parts({{inside, L"inside"}, {row, L"row"}, {fit, L"labels fit"}, {named, L"name"},
                              {own_key, L"access key"}, {tab, L"Tab order"}, {shows_off, L"shows off"}, {toggled, L"Space"},
                              {enables_apply, L"enables Apply"}, {written, L"written"}}));

    const bool old_file = write_bytes(ctx.lexicon_path, "{ \"version\": 1, \"links\": \"site\", \"numbers\": true, \"symbols\": true, \"bias\": \"common\" }\n");
    dlg = open();
    page = page_of(dlg);
    const bool ticked = old_file && page && IsDlgButtonChecked(page, IDC_SYMBOL_REPEATS) == BST_CHECKED && !IsWindowEnabled(GetDlgItem(dlg, IDC_APPLY));
    if (dlg) DestroyWindow(dlg);
    t.check(ticked, L"the repeated-symbol box: a 1.5 lexicon file, without \"symbol_repeats\", shows it ticked; Apply disabled");
}

// The Speech text page's 1.2 rows (spec 3.4a), in windows opened on no stored settings (as check_symbols_box). On a
// lexicon file that says "repeated_letters": false, "long_words": false, "long_word_limit": 35 both boxes show unticked
// and the limit 35, disabled with its spin and labels. The rows lie inside the page; the two boxes and the limit are
// named for screen readers (the limit with its unit, "longer than (characters):"); their access keys (the label's for
// the limit) are used by no other control of the page or of the window around the tabs; the spin is the limit's buddy,
// at its right edge before the unit, and runs 10..100. Ticking Skip long words enables the limit, its spin and labels
// and Apply, and the label's key leads to the limit; 500 typed and applied is written and shown as 100; unticking
// disables them again. A window on a 1.1 file, without the keys, shows both boxes ticked and the limit 20.
void check_filter_boxes(HINSTANCE instance, const DialogContext& ctx, SelfTestLog& t) {
    delete_user_settings(ctx.settings_key.c_str());
    TextRules off;
    off.repeated_letters = false;
    off.long_words = false;
    off.long_word_limit = 35;
    std::string error;
    const bool saved = save_lexicon(ctx.lexicon_path, off, error);
    DialogContext window_ctx = ctx;
    window_ctx.check_voice = false;
    const auto open = [&] {
        return CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, MainDialogProc, reinterpret_cast<LPARAM>(&window_ctx));
    };
    const auto page_of = [](HWND dialog) {
        const auto* d = dialog ? reinterpret_cast<const MainDialog*>(GetWindowLongPtrW(dialog, DWLP_USER)) : nullptr;
        return d ? d->text.hwnd() : nullptr;
    };
    HWND dlg = open();
    HWND page = page_of(dlg);
    const auto get = [&page](int id) { return page ? GetDlgItem(page, id) : nullptr; };
    const HWND letters = get(IDC_LETTERS), long_words = get(IDC_LONG_WORDS), label = get(IDC_LONG_WORD_LABEL);
    const HWND limit = get(IDC_LONG_WORD_LIMIT), spin = get(IDC_LONG_WORD_SPIN), unit = get(IDC_LONG_WORD_UNIT);
    if (!saved || !letters || !long_words || !label || !limit || !spin || !unit) {
        t.check(false, L"the 1.2 rows: a window on a lexicon file with the 1.2 keys shows them (" + to_utf16(error) + L")");
        if (dlg) DestroyWindow(dlg);
        return;
    }
    const HWND apply = GetDlgItem(dlg, IDC_APPLY);
    const HWND with_limit[] = {label, limit, spin, unit};
    // Whether the limit, its spin and its two labels are all enabled (true) or all disabled (false).
    const auto limit_controls_are = [&with_limit](bool enabled) {
        return std::all_of(std::begin(with_limit), std::end(with_limit), [enabled](HWND c) { return (IsWindowEnabled(c) != FALSE) == enabled; });
    };
    const bool unticked = IsDlgButtonChecked(page, IDC_LETTERS) == BST_UNCHECKED && IsDlgButtonChecked(page, IDC_LONG_WORDS) == BST_UNCHECKED;
    const bool shows_35 = window_text(limit) == L"35";
    const bool limit_off = limit_controls_are(false), apply_off = !IsWindowEnabled(apply);
    t.check(unticked && shows_35 && limit_off && apply_off,
            L"the 1.2 rows: a lexicon file with \"repeated_letters\": false, \"long_words\": false, \"long_word_limit\": 35 shows both boxes "
            L"unticked and the limit 35, disabled with its spin and labels; Apply disabled" +
                failed_parts({{unticked, L"unticked"}, {shows_35, L"35"}, {limit_off, L"limit disabled"}, {apply_off, L"Apply disabled"}}));

    RECT area{};
    GetClientRect(page, &area);
    bool inside = true;
    LONG bottom = 0;
    for (const HWND control : {letters, long_words, label, limit, spin, unit}) {
        const RECT r = rect_in(page, control);
        inside = inside && r.left >= area.left && r.top >= area.top && r.right <= area.right && r.bottom <= area.bottom;
        bottom = std::max(bottom, r.bottom);
    }
    const std::wstring names[] = {msaa_name(letters, CHILDID_SELF), msaa_name(long_words, CHILDID_SELF), msaa_name(limit, CHILDID_SELF)};
    const bool named = names[0] == L"Shorten runs of the same letter to three" && names[1] == L"Skip long words" &&
                       names[2] == L"longer than (characters):";
    const wchar_t keys[] = {access_key(letters), access_key(long_words), access_key(label)};
    const bool own_keys = std::all_of(std::begin(keys), std::end(keys), [&](wchar_t key) { return key != 0 && controls_with_key(dlg, page, key) == 1; });
    INT low = 0, high = 0;
    SendMessageW(spin, UDM_GETRANGE32, reinterpret_cast<WPARAM>(&low), reinterpret_cast<LPARAM>(&high));
    const RECT box = rect_in(page, limit), arrows = rect_in(page, spin), after = rect_in(page, unit);
    const bool buddy = reinterpret_cast<HWND>(SendMessageW(spin, UDM_GETBUDDY, 0, 0)) == limit && low == 10 && high == 100;
    const bool placed = arrows.left >= box.left && arrows.left <= box.right + 1 && arrows.right <= after.left && arrows.top < box.bottom &&
                        arrows.bottom > box.top;
    constexpr int kCheckLead = 13 + 4;   // a check box's box and the gap before its text (draw_check_box; the visual style's are no wider)
    const int rooms[] = {room_left(letters, kCheckLead), room_left(long_words, kCheckLead), room_left(label, 0), room_left(unit, 0)};
    const bool fit = std::all_of(std::begin(rooms), std::end(rooms), [](int room) { return room >= 0; });
    std::wstring alts, spare;
    for (const wchar_t key : keys) alts += std::wstring(alts.empty() ? L"Alt+" : L", Alt+") + (key ? std::wstring(1, key) : std::wstring(L"none"));
    for (const int room : rooms) spare += (spare.empty() ? L"" : L", ") + std::to_wstring(room);
    t.check(inside && named && own_keys && buddy && placed && fit,
            L"the 1.2 rows: inside the Speech text page (bottom " + std::to_wstring(bottom) + L" of " + std::to_wstring(area.bottom) +
                L" px), named for screen readers (" + names[0] + L" / " + names[1] + L" / " + names[2] + L"), their own access keys (" + alts +
                L"), the spin is the limit's buddy at its right edge before the unit, 10..100, every text on one line (" + spare +
                L" px to spare)" +
                failed_parts({{inside, L"inside"}, {named, L"names"}, {own_keys, L"access keys"}, {buddy, L"buddy and range"}, {placed, L"spin placed"},
                              {fit, L"texts fit"}}));

    CheckDlgButton(page, IDC_LONG_WORDS, BST_CHECKED);   // what a click does: the box checks itself and tells its page
    click(page, IDC_LONG_WORDS);
    const bool enables = limit_controls_are(true) && IsWindowEnabled(apply);
    const bool leads = GetNextDlgTabItem(page, label, FALSE) == limit;   // where the dialog manager sends the label's access key
    SetWindowTextW(limit, L"500");
    click(dlg, IDC_APPLY);
    TextRules back;
    const bool written = load_lexicon(ctx.lexicon_path, back, error) && back.long_words && !back.repeated_letters && back.long_word_limit == 100;
    const bool shown = window_text(limit) == L"100" && !IsWindowEnabled(apply);
    CheckDlgButton(page, IDC_LONG_WORDS, BST_UNCHECKED);
    click(page, IDC_LONG_WORDS);
    const bool disables = limit_controls_are(false) && IsWindowEnabled(apply);
    DestroyWindow(dlg);
    t.check(enables && leads && written && shown && disables,
            L"the 1.2 rows: ticking Skip long words enables the limit, its spin and labels and Apply, and Alt+H leads to the limit; 500 "
            L"applied is written and shown as 100; unticking disables them again" +
                failed_parts({{enables, L"enables"}, {leads, L"Alt+H"}, {written, L"written"}, {shown, L"shown"}, {disables, L"disables"}}));

    const bool old_file = write_bytes(ctx.lexicon_path, "{ \"version\": 1, \"links\": \"site\", \"numbers\": true, \"symbols\": true }\n");
    dlg = open();
    page = page_of(dlg);
    const bool defaults = old_file && page && IsDlgButtonChecked(page, IDC_LETTERS) == BST_CHECKED &&
                          IsDlgButtonChecked(page, IDC_LONG_WORDS) == BST_CHECKED && window_text(GetDlgItem(page, IDC_LONG_WORD_LIMIT)) == L"20" &&
                          IsWindowEnabled(GetDlgItem(page, IDC_LONG_WORD_LIMIT)) && !IsWindowEnabled(GetDlgItem(dlg, IDC_APPLY));
    if (dlg) DestroyWindow(dlg);
    t.check(defaults, L"the 1.2 rows: a 1.1 lexicon file, without the 1.2 keys, shows both boxes ticked and the limit 20, enabled; Apply disabled");
}

// What a file holds (empty when it cannot be read): the lexicon file as save_lexicon wrote it.
std::string read_bytes(const std::wstring& path) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size{};
    std::string bytes;
    if (GetFileSizeEx(file, &size) && size.QuadPart < (1 << 20)) bytes.assign(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    if (bytes.empty() || !ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr)) got = 0;
    CloseHandle(file);
    bytes.resize(got);
    return bytes;
}

// The Speech text page's Normalization bias drop-down (spec 3.4a, 1.3), in windows opened on no stored settings (as
// check_symbols_box). It lists the seven biases in order; the static before it names it for screen readers and has an
// access key that no other control of the page or of the window around the tabs has, which leads to it; the row lies
// inside the page, and the page's rows from the replacements list down to the Numbers box follow one another without
// overlapping, the list keeping at least three rows in view (four at 150 % scaling, three at 100 %). A lexicon file that
// says "bias": "medical" shows Medical with Apply disabled;
// choosing Military enables Apply, which writes "bias": "military". A file without the key (before 1.3), or with a name
// that is no bias, shows Common with Apply disabled.
void check_bias_box(HINSTANCE instance, const DialogContext& ctx, SelfTestLog& t) {
    delete_user_settings(ctx.settings_key.c_str());
    TextRules medical;
    medical.bias = L"medical";
    std::string error;
    const bool saved = save_lexicon(ctx.lexicon_path, medical, error);
    DialogContext window_ctx = ctx;
    window_ctx.check_voice = false;
    const auto open = [&] {
        return CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, MainDialogProc, reinterpret_cast<LPARAM>(&window_ctx));
    };
    const auto page_of = [](HWND dialog) {
        const auto* d = dialog ? reinterpret_cast<const MainDialog*>(GetWindowLongPtrW(dialog, DWLP_USER)) : nullptr;
        return d ? d->text.hwnd() : nullptr;
    };
    HWND dlg = open();
    HWND page = page_of(dlg);
    const HWND label = page ? GetDlgItem(page, IDC_BIAS_LABEL) : nullptr;
    const HWND combo = page ? GetDlgItem(page, IDC_BIAS) : nullptr;
    if (!saved || !label || !combo) {
        t.check(false, L"the bias drop-down: a window on a lexicon file with \"bias\": \"medical\" shows it (" + to_utf16(error) + L")");
        if (dlg) DestroyWindow(dlg);
        return;
    }
    const HWND apply = GetDlgItem(dlg, IDC_APPLY);

    const int count = ComboBox_GetCount(combo);
    bool listed = count == static_cast<int>(bias_titles().size());
    std::wstring items;
    for (int i = 0; i < count; ++i) {
        std::wstring text(static_cast<size_t>(std::max(0, ComboBox_GetLBTextLen(combo, i))) + 1, L'\0');
        text.resize(static_cast<size_t>(std::max(0, ComboBox_GetLBText(combo, i, text.data()))));
        listed = listed && static_cast<size_t>(i) < bias_titles().size() && text == bias_titles()[static_cast<size_t>(i)];
        items += (items.empty() ? L"" : L", ") + text;
    }
    const std::wstring name = msaa_name(combo, CHILDID_SELF);
    const wchar_t key = access_key(label);
    const bool own_key = key != 0 && controls_with_key(dlg, page, key) == 1;
    const bool leads = GetNextDlgTabItem(page, label, FALSE) == combo;   // where the dialog manager sends the label's access key
    RECT area{};
    GetClientRect(page, &area);
    const RECT label_rect = rect_in(page, label), combo_rect = rect_in(page, combo);
    bool inside = true;
    for (const RECT& r : {label_rect, combo_rect})
        inside = inside && r.left >= area.left && r.top >= area.top && r.right <= area.right && r.bottom <= area.bottom;
    // The rows top to bottom; each must start below the one before it ends.
    const std::vector<std::vector<int>> rows = {{IDC_REPL_LIST}, {IDC_REPL_ADD, IDC_REPL_EDIT, IDC_REPL_REMOVE},
                                                {IDC_CENSOR_ENABLE, IDC_CENSOR_WORD, IDC_CENSOR_EDITLIST}, {IDC_LINKS_LABEL, IDC_LINKS},
                                                {IDC_BIAS_LABEL, IDC_BIAS}, {IDC_NUMBERS}};
    bool ordered = true;
    LONG above = area.top;
    std::wstring gaps;
    for (size_t k = 0; k < rows.size(); ++k) {
        LONG top = area.bottom, bottom = area.top;
        for (const int id : rows[k]) {
            const RECT r = rect_in(page, GetDlgItem(page, id));
            top = std::min(top, r.top);
            bottom = std::max(bottom, r.bottom);
        }
        ordered = ordered && top >= above;
        if (k > 0) gaps += (gaps.empty() ? L"" : L", ") + std::to_wstring(top - above);
        above = bottom;
    }
    const int visible_rows = ListView_GetCountPerPage(GetDlgItem(page, IDC_REPL_LIST));
    const int room = room_left(label, 0);
    const std::wstring alt = key ? std::wstring(1, key) : std::wstring(L"none");
    t.check(listed && name == L"Normalization bias:" && own_key && leads && inside && ordered && visible_rows >= 3 && room >= 0,
            L"the bias drop-down: lists " + items + L"; named for screen readers (" + name + L"); its label's own access key (Alt+" + alt +
                L") leads to it; inside the Speech text page (bottom " + std::to_wstring(combo_rect.bottom) + L" of " + std::to_wstring(area.bottom) +
                L" px); the rows from the replacements list to Numbers do not overlap (gaps " + gaps + L" px), the list shows " +
                std::to_wstring(visible_rows) + L" rows; the label on one line (" + std::to_wstring(room) + L" px to spare)" +
                failed_parts({{listed, L"items"}, {name == L"Normalization bias:", L"name"}, {own_key, L"access key"}, {leads, L"leads"},
                              {inside, L"inside"}, {ordered, L"rows"}, {visible_rows >= 3, L"list rows"}, {room >= 0, L"label fits"}}));

    const bool shows_medical = ComboBox_GetCurSel(combo) == 3 && !IsWindowEnabled(apply);
    ComboBox_SetCurSel(combo, 6);   // what choosing Military does: the box selects it and tells its page
    SendMessageW(page, WM_COMMAND, MAKEWPARAM(IDC_BIAS, CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
    const bool enables = IsWindowEnabled(apply) != FALSE;
    click(dlg, IDC_APPLY);
    TextRules back;
    const bool written = load_lexicon(ctx.lexicon_path, back, error) && back.bias == L"military" &&
                         read_bytes(ctx.lexicon_path).find("\"bias\": \"military\"") != std::string::npos && !IsWindowEnabled(apply);
    DestroyWindow(dlg);
    t.check(shows_medical && enables && written,
            L"the bias drop-down: a lexicon file with \"bias\": \"medical\" shows Medical, Apply disabled; choosing Military enables Apply, "
            L"which writes \"bias\": \"military\"" +
                failed_parts({{shows_medical, L"shows Medical"}, {enables, L"enables Apply"}, {written, L"written"}}));

    bool common = true;
    for (const char* file : {"{ \"version\": 1, \"links\": \"site\", \"long_word_limit\": 20 }\n", "{ \"version\": 1, \"bias\": \"nonsense\" }\n"}) {
        const bool old_file = write_bytes(ctx.lexicon_path, file);
        dlg = open();
        page = page_of(dlg);
        common = common && old_file && page && ComboBox_GetCurSel(GetDlgItem(page, IDC_BIAS)) == 1 && !IsWindowEnabled(GetDlgItem(dlg, IDC_APPLY));
        if (dlg) DestroyWindow(dlg);
    }
    t.check(common, L"the bias drop-down: a lexicon file without \"bias\" (1.2), or with \"bias\": \"nonsense\", shows Common; Apply disabled");
}

// The 1.6 "roman_numerals" switch, which has no control (spec 3.4c), in a window opened on no stored settings (as
// check_symbols_box) and on a lexicon file that says "roman_numerals": false: the window opens with Apply disabled (the
// switch is no change), and unticking Numbers and applying writes "numbers": false with "roman_numerals" still false.
void check_roman_switch_kept(HINSTANCE instance, const DialogContext& ctx, SelfTestLog& t) {
    delete_user_settings(ctx.settings_key.c_str());
    TextRules off;
    off.roman_numerals = false;
    off.foreign_scripts = false;   // the 1.7 switch (spec 3.4e), which has no control either
    std::string error;
    const bool saved = save_lexicon(ctx.lexicon_path, off, error);
    DialogContext window_ctx = ctx;
    window_ctx.check_voice = false;
    const HWND dlg = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, MainDialogProc, reinterpret_cast<LPARAM>(&window_ctx));
    const auto* d = dlg ? reinterpret_cast<const MainDialog*>(GetWindowLongPtrW(dlg, DWLP_USER)) : nullptr;
    const HWND page = d ? d->text.hwnd() : nullptr;
    if (!saved || !page || !GetDlgItem(page, IDC_NUMBERS)) {
        t.check(false, L"the roman_numerals switch: a window on a lexicon file with \"roman_numerals\": false opens (" + to_utf16(error) + L")");
        if (dlg) DestroyWindow(dlg);
        return;
    }
    const HWND apply = GetDlgItem(dlg, IDC_APPLY);
    const bool unchanged = !IsWindowEnabled(apply);
    CheckDlgButton(page, IDC_NUMBERS, BST_UNCHECKED);   // what a click does: the box unchecks itself and tells its page
    click(page, IDC_NUMBERS);
    click(dlg, IDC_APPLY);
    TextRules back;
    const bool kept = load_lexicon(ctx.lexicon_path, back, error) && !back.numbers && !back.roman_numerals && !back.foreign_scripts &&
                      read_bytes(ctx.lexicon_path).find("\"roman_numerals\": false") != std::string::npos &&
                      read_bytes(ctx.lexicon_path).find("\"foreign_scripts\": false") != std::string::npos;
    DestroyWindow(dlg);
    t.check(unchanged && kept,
            L"the roman_numerals switch: a lexicon file with \"roman_numerals\": false opens with Apply disabled; unticking Numbers and "
            L"applying writes \"numbers\": false and keeps \"roman_numerals\": false and \"foreign_scripts\": false" +
                failed_parts({{unchanged, L"Apply disabled"}, {kept, L"kept"}}));
}

// The dark window as WM_PRINT paints it, hidden as it is: a check box's label in the palette's text colour (the visual
// style would draw it black), the tab strip on the palette's window colour with the selected tab drawn last, over its
// neighbour, a disabled label in the palette's disabled colour, and the Speech text page's spin button (the long-word
// limit) in the palette's control and border colours; the painters hand a DC they were given back as it came. Returns
// where the Advanced box's caption starts (caption_offset), for the comparison with the light window.
int check_dark_painting(HWND dark, HWND voice_page, HWND text_page, SelfTestLog& t) {
    const theme::Palette& p = theme::palette();
    const Capture shot(dark);
    const int dpi = static_cast<int>(GetDpiForWindow(dark));
    RECT label = shot.rect_of(GetDlgItem(dark, IDC_DEFAULT_VOICE));
    label.left += MulDiv(13 + 4, dpi, 96);   // the box and the gap before its text (draw_check_box)
    const int bright = shot.count(label, p.text), black = shot.count(label, RGB(0, 0, 0));
    t.check(bright > 0 && black == 0, L"WM_PRINT of the hidden dark window: a check box's label in the palette's text colour (" +
                                          std::to_wstring(bright) + L" px), none of it black");
    const HWND tabs = GetDlgItem(dark, IDC_TABS);
    const RECT strip = shot.rect_of(tabs);
    RECT voice{};
    TabCtrl_GetItemRect(tabs, 0, &voice);
    const int row = strip.top + (voice.top + voice.bottom) / 2;
    const int edge = strip.left + voice.right + MulDiv(2, dpi, 96) - 1;   // the selected tab's right edge: paint_tabs raises it
    t.check(TabCtrl_GetCurSel(tabs) == 0 && shot.at(strip.right - 3, row) == p.window, L"WM_PRINT: the tab strip's background is the palette's window colour");
    t.check(shot.at(edge, row) == p.border && shot.at(edge - 1, row) == p.control,
            L"WM_PRINT: the selected tab (Voice) is drawn last, its right edge and face over its neighbour (Speech text)");
    // The Voice page has no label that is ever disabled: the pause's is, for this one picture.
    const HWND disabled = GetDlgItem(voice_page, IDC_PAUSE_LABEL);
    EnableWindow(disabled, FALSE);
    const int grey = Capture(dark).count(shot.rect_of(disabled), p.disabled_text);
    t.check(!IsWindowEnabled(disabled) && grey > 0, L"WM_PRINT: a disabled label (the pause's, disabled for the check) in the palette's disabled colour (" +
                                                        std::to_wstring(grey) + L" px)");
    t.check(keeps_dc(GetDlgItem(dark, IDC_TEST_GROUP)) && keeps_dc(disabled) && keeps_dc(GetDlgItem(voice_page, IDC_PAUSE_SPIN)),
            L"the group box, disabled label and spin button painters give a DC handed to them with WM_PRINTCLIENT back as it came");
    EnableWindow(disabled, TRUE);
    const Capture text_shot(text_page);   // the page is hidden behind the Voice page: WM_PRINT paints it all the same
    const RECT spin = text_shot.rect_of(GetDlgItem(text_page, IDC_LONG_WORD_SPIN));
    const int faces = text_shot.count(spin, p.control), frames = text_shot.count(spin, p.border);
    t.check(faces > 0 && frames > 0, L"WM_PRINT of the hidden Speech text page: the long-word limit's spin button in the palette's control and border colours (" +
                                         std::to_wstring(faces) + L" and " + std::to_wstring(frames) + L" px)");
    // The 1.6 box on the symbol-run box's row is painted as that box is: its label in the palette's text colour.
    int lit[2] = {}, black_ink[2] = {};
    for (const int k : {0, 1}) {
        RECT box_label = text_shot.rect_of(GetDlgItem(text_page, k == 0 ? IDC_SYMBOLS : IDC_SYMBOL_REPEATS));
        box_label.left += MulDiv(13 + 4, dpi, 96);
        lit[k] = text_shot.count(box_label, p.text);
        black_ink[k] = text_shot.count(box_label, RGB(0, 0, 0));
    }
    t.check(lit[0] > 0 && lit[1] > 0 && black_ink[0] == 0 && black_ink[1] == 0,
            L"WM_PRINT of the hidden Speech text page: the repeated-symbol box's label in the palette's text colour as the symbol-run box's (" +
                std::to_wstring(lit[1]) + L" and " + std::to_wstring(lit[0]) + L" px), none of either black");
    return caption_offset(shot, GetDlgItem(dark, IDC_TEST_GROUP), true);
}

// A custom draw's answer left in a page's DWLP_MSGRESULT is no answer to the next notification: the voices list's
// selection still changes both ways. The list painted through WM_PRINTCLIENT may leave 0 (its last stage's answer), so
// the answer a check box's custom draw gives (CDRF_SKIPDEFAULT, which would veto LVN_ITEMCHANGING) is left there too.
void check_stale_result(HWND voice_page, SelfTestLog& t) {
    const HWND list = GetDlgItem(voice_page, IDC_VOICE_LIST);
    const HDC screen = GetDC(nullptr);
    const HDC dc = CreateCompatibleDC(screen);
    const HBITMAP bitmap = CreateCompatibleBitmap(screen, 400, 200);
    ReleaseDC(nullptr, screen);
    const HGDIOBJ old = SelectObject(dc, bitmap);
    const auto paint = [&] {
        SendMessageW(list, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
        return GetWindowLongPtrW(voice_page, DWLP_MSGRESULT);
    };
    paint();
    SetWindowLongPtrW(voice_page, DWLP_MSGRESULT, CDRF_SKIPDEFAULT);
    const LONG_PTR left = GetWindowLongPtrW(voice_page, DWLP_MSGRESULT);
    ListView_SetItemState(list, 0, 0, LVIS_SELECTED);
    const bool deselected = (ListView_GetItemState(list, 0, LVIS_SELECTED) & LVIS_SELECTED) == 0;
    paint();
    SetWindowLongPtrW(voice_page, DWLP_MSGRESULT, CDRF_SKIPDEFAULT);
    ListView_SetItemState(list, 0, LVIS_SELECTED, LVIS_SELECTED);
    const bool selected = (ListView_GetItemState(list, 0, LVIS_SELECTED) & LVIS_SELECTED) != 0;
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    t.check(left != 0 && deselected && selected, L"a custom draw's answer left in the Voice page's DWLP_MSGRESULT (" + std::to_wstring(left) +
                                                      L") vetoes no selection change in the voices list");
}

// The theme (spec 3.3a), forced dark and then light, whatever the Windows app mode: the dark window paints with the
// palette, keeps every name a screen reader reads and stays dark through a setting or system colour change that leaves
// the decision as it was, which repaints nothing; the light one is the 1.0 window, which a system colour change only
// passes on to its controls; a dark one switched to light gets the light window's defaults again, its lists the system
// colours (again after a system colour change, as for High Contrast), and back to dark the dark ones. Under High
// Contrast neither paints dark. Runs last: it changes the process's theme mode.
void check_theme(HINSTANCE instance, const DialogContext& ctx, SelfTestLog& t) {
    DialogContext window_ctx = ctx;
    window_ctx.check_voice = false;
    const bool high_contrast = theme::high_contrast_active();
    const std::wstring unless_hc = high_contrast ? L" (High Contrast is on: the window must stay light)" : L"";
    const auto open = [&] {
        return CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, MainDialogProc, reinterpret_cast<LPARAM>(&window_ctx));
    };
    const auto page_of = [](HWND dialog, int index) {
        const auto* d = reinterpret_cast<const MainDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
        return d ? (index == 0 ? d->voice.hwnd() : d->text.hwnd()) : nullptr;
    };

    theme::init(theme::Mode::Dark);
    const HWND dark = open();
    t.check(dark != nullptr, L"theme: a window is created with --theme dark");
    if (!dark) return;
    const HWND tabs = GetDlgItem(dark, IDC_TABS), list = GetDlgItem(page_of(dark, 0), IDC_VOICE_LIST);
    t.check(theme::dark_active() == !high_contrast, L"--theme dark: the window is dark" + unless_hc);
    INT_PTR brush = 0;
    const HDC dc = GetDC(dark);
    const bool painted = theme::on_ctlcolor(dark, WM_CTLCOLORDLG, reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(dark), &brush);
    ReleaseDC(dark, dc);
    if (!high_contrast) {
        t.check(painted && brush_color(brush) == theme::palette().window, L"WM_CTLCOLORDLG answers a brush of the palette's window colour");
        t.check(has_style(tabs, TCS_OWNERDRAWFIXED), L"the tab strip's items are owner-drawn (TCS_OWNERDRAWFIXED)");
        t.check(ListView_GetBkColor(list) == theme::palette().control, L"the pages are painted too: the voices list has the palette's control colour");
    } else {
        t.check(!painted, L"under High Contrast WM_CTLCOLORDLG is left to the system colours");
    }
    t.check(msaa_name(tabs, 1) == L"Voice" && msaa_name(tabs, 2) == L"Speech text", L"the tabs keep their names for screen readers (MSAA): Voice, Speech text");
    t.check(msaa_name(GetDlgItem(dark, IDC_DEFAULT_VOICE), CHILDID_SELF) == L"Use Kokoro TTS as the default Windows voice" &&
                msaa_name(GetDlgItem(page_of(dark, 1), IDC_NUMBERS), CHILDID_SELF).starts_with(L"Help English voices with numbers"),
            L"the custom-drawn check boxes keep their names for screen readers (MSAA)");
    int dark_caption = -1;
    if (!high_contrast) {
        dark_caption = check_dark_painting(dark, page_of(dark, 0), page_of(dark, 1), t);
        check_stale_result(page_of(dark, 0), t);
    }
    const auto lists_of = [&page_of](HWND dialog) {
        return std::pair<HWND, HWND>{GetDlgItem(page_of(dialog, 0), IDC_VOICE_LIST), GetDlgItem(page_of(dialog, 1), IDC_REPL_LIST)};
    };
    SendMessageW(dark, WM_SYSCOLORCHANGE, 0, 0);   // High Contrast switched on or off: the window passes it on
    bool readable = IsWindow(dark) != FALSE;
    for (const HWND l : {lists_of(dark).first, lists_of(dark).second})
        readable = readable && ListView_GetTextColor(l) != ListView_GetBkColor(l) &&
                   (high_contrast || (ListView_GetBkColor(l) == theme::palette().control && ListView_GetTextColor(l) == theme::palette().text));
    t.check(readable, L"WM_SYSCOLORCHANGE in the dark window leaves its lists readable: the palette's text on its control colour");
    const unsigned painted_before = theme::apply_count();
    t.check(!theme::on_setting_change(dark, reinterpret_cast<LPARAM>(L"ImmersiveColorSet")) && theme::apply_count() == painted_before,
            L"WM_SETTINGCHANGE \"ImmersiveColorSet\" that leaves the decision as it was (an accent colour change) repaints nothing");

    theme::init(theme::Mode::Light);
    t.check(!theme::dark_active(), L"--theme light: the window is light");
    INT_PTR unused = 0;
    t.check(!theme::on_ctlcolor(dark, WM_CTLCOLORDLG, 0, reinterpret_cast<LPARAM>(dark), &unused), L"light: WM_CTLCOLORDLG is left to the dialog manager");
    const HWND light = open();
    t.check(light != nullptr, L"theme: a window is created with --theme light");
    if (light) {
        const HWND light_list = GetDlgItem(page_of(light, 0), IDC_VOICE_LIST);
        t.check(!has_style(GetDlgItem(light, IDC_TABS), TCS_OWNERDRAWFIXED) && background_of(light).first == BS_SOLID &&
                    (high_contrast || background_of(page_of(light, 0)).first != BS_SOLID),
                L"light: the 1.0 window (tabs drawn by the visual style, a plain dialog background, the pages' tab texture)");
        if (!high_contrast) {
            const int light_caption = caption_offset(Capture(light), GetDlgItem(light, IDC_TEST_GROUP), false);
            t.check(dark_caption >= 0 && std::abs(dark_caption - light_caption) <= 1,
                    L"a group box's caption starts where the light window's does (Test: " + std::to_wstring(dark_caption) + L" px dark, " +
                        std::to_wstring(light_caption) + L" px light)");
        }
        const unsigned light_before = theme::apply_count();
        SendMessageW(light, WM_SYSCOLORCHANGE, 0, 0);
        t.check(theme::apply_count() == light_before && !has_style(GetDlgItem(light, IDC_TABS), TCS_OWNERDRAWFIXED) &&
                    ListView_GetBkColor(light_list) == GetSysColor(COLOR_WINDOW) && ListView_GetTextColor(light_list) == CLR_DEFAULT,
                L"light: WM_SYSCOLORCHANGE is passed on to the controls and paints nothing (the 1.0 window)");
        const unsigned switch_before = theme::apply_count();
        const bool switched = theme::on_setting_change(dark, reinterpret_cast<LPARAM>(L"ImmersiveColorSet"));   // the dark window follows
        t.check(high_contrast ? !switched : switched && theme::apply_count() == switch_before + 1,
                L"WM_SETTINGCHANGE \"ImmersiveColorSet\" that switches the decision repaints the dark window, light" + unless_hc);
        bool same = !has_style(tabs, TCS_OWNERDRAWFIXED) && background_of(dark) == background_of(light);
        for (int i = 0; i < 2; ++i) same = same && background_of(page_of(dark, i)) == background_of(page_of(light, i));
        same = same && ListView_GetBkColor(list) == ListView_GetBkColor(light_list) && ListView_GetTextColor(list) == ListView_GetTextColor(light_list) &&
               ListView_GetTextBkColor(list) == ListView_GetTextBkColor(light_list);
        t.check(same, L"a dark window switched to light gets the light window's tab strip, backgrounds and list colours back");
        // A list view keeps a background colour it was given, through system colour changes too; a window switched back to
        // light sets the system's again on WM_SYSCOLORCHANGE (High Contrast switched on while it was dark). Its text
        // colours are the defaults, which follow the system colours by themselves.
        bool system_colours = true;
        for (const HWND l : {lists_of(dark).first, lists_of(dark).second}) {
            system_colours = system_colours && ListView_GetBkColor(l) == GetSysColor(COLOR_WINDOW) && ListView_GetTextColor(l) == CLR_DEFAULT &&
                             ListView_GetTextBkColor(l) == CLR_DEFAULT;
            if (!high_contrast) ListView_SetBkColor(l, RGB(1, 2, 3));   // a colour read before the system colours changed
        }
        if (!high_contrast) {
            SendMessageW(dark, WM_SYSCOLORCHANGE, 0, 0);
            for (const HWND l : {lists_of(dark).first, lists_of(dark).second})
                system_colours = system_colours && ListView_GetBkColor(l) == GetSysColor(COLOR_WINDOW);
        }
        t.check(system_colours, L"switched to light, its lists have the system colours, set again on WM_SYSCOLORCHANGE (a High Contrast switch)");
        DestroyWindow(light);
        // Back to dark once the pages have painted their light tab texture: what a push button's edges are drawn from
        // is the palette again, not the texture.
        const COLORREF light_page = printed_background(page_of(dark, 0));
        theme::init(theme::Mode::Dark);
        theme::apply(dark);
        if (!high_contrast)
            t.check(light_page != theme::palette().window && printed_background(page_of(dark, 0)) == theme::palette().window &&
                        printed_background(page_of(dark, 1)) == theme::palette().window,
                    L"switched back to dark, the pages give the controls on them the palette's background, not the light tab texture");
    }
    DestroyWindow(dark);
}
} // namespace

INT_PTR CALLBACK MainDialogProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    try {
        auto* dialog = reinterpret_cast<MainDialog*>(GetWindowLongPtrW(hwnd, DWLP_USER));
        switch (message) {
            case WM_INITDIALOG:
                dialog = new MainDialog(*reinterpret_cast<const DialogContext*>(lparam));
                SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(dialog));
                return dialog->init(hwnd);
            case WM_COMMAND:
                if (!dialog) return FALSE;
                if (dialog->command(LOWORD(wparam), HIWORD(wparam))) return TRUE;
                return dialog->forward_to_page(wparam, lparam);
            case WM_CTLCOLORDLG:
            case WM_CTLCOLORSTATIC:
            case WM_CTLCOLORBTN:
            case WM_CTLCOLOREDIT:
            case WM_CTLCOLORLISTBOX: {   // the dark theme's colours (theme.h); light mode keeps the defaults
                INT_PTR brush = 0;
                return theme::on_ctlcolor(hwnd, message, wparam, lparam, &brush) ? brush : FALSE;
            }
            case WM_NOTIFY: {
                INT_PTR result = 0;
                if (theme::on_notify(hwnd, lparam, &result)) {
                    SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, result);
                    return TRUE;
                }
                return dialog ? dialog->notify(reinterpret_cast<const NMHDR*>(lparam)) : FALSE;
            }
            case WM_DRAWITEM: return theme::on_drawitem(hwnd, lparam) ? TRUE : FALSE;   // the tab strip's items
            case WM_SETTINGCHANGE:   // Windows switched between light and dark apps, or High Contrast: the pages follow
                theme::on_setting_change(hwnd, lparam);
                return FALSE;
            case WM_SYSCOLORCHANGE:   // to the controls too (top-level windows pass it on), and the theme follows
                theme::on_syscolor_change(hwnd);
                return FALSE;
            case WM_DPICHANGED: PostMessageW(hwnd, kRelayout, 0, 0); return FALSE;   // the dialog manager rescales first
            case kRelayout:
                if (dialog) dialog->layout_pages();
                return TRUE;
            case kCheckDone:
                if (dialog) dialog->check_done();
                return TRUE;
            case WM_DESTROY:
                if (dialog) dialog->destroy();
                return FALSE;
            case WM_NCDESTROY:
                SetWindowLongPtrW(hwnd, DWLP_USER, 0);
                delete dialog;
                return FALSE;
            default: return FALSE;
        }
    } catch (...) {   // nothing may unwind into the dialog manager
        return FALSE;
    }
}

int run_selftest(HINSTANCE instance, const DialogContext& ctx) {
    SelfTestLog t;
    t.line(L"model " + ctx.model_dir + L", settings HKCU\\" + ctx.settings_key + L", speech text rules " + ctx.lexicon_path);
    // The self-test deletes the key and the file it is given, before it starts and when it is done: never the user's.
    const bool user_key = holds_user_settings(ctx.settings_key);
    const bool user_rules = same_text(full_path(ctx.lexicon_path), full_path(lexicon_path()));
    if (user_key)
        t.line(L"refused: --settings-key \"" + ctx.settings_key + L"\" holds the user's own settings (HKCU\\" + kUserSettingsKey +
               L"), which the self-test would delete");
    if (user_rules)
        t.line(L"refused: --lexicon \"" + ctx.lexicon_path + L"\" is the user's own speech text rules file, which the self-test would delete");
    if (user_key || user_rules) return 2;
    delete_user_settings(ctx.settings_key.c_str());
    DeleteFileW(ctx.lexicon_path.c_str());
    // This window starts no voice host (its voice check is off); check_missing_voice below runs the check itself.
    DialogContext window_ctx = ctx;
    window_ctx.check_voice = false;
    HWND dlg = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, MainDialogProc, reinterpret_cast<LPARAM>(&window_ctx));
    t.check(dlg != nullptr && !has_style(dlg, WS_VISIBLE), L"the dialog is created, hidden");
    if (!dlg) return 1;
    auto* d = reinterpret_cast<MainDialog*>(GetWindowLongPtrW(dlg, DWLP_USER));
    const HWND voice_page = d->voice.hwnd(), text_page = d->text.hwnd();
    const HWND tabs = GetDlgItem(dlg, IDC_TABS);

    const HWND list = GetDlgItem(voice_page, IDC_VOICE_LIST);
    const size_t listed = catalogue_size(ctx.model_dir);
    t.check(listed > 0 && ListView_GetItemCount(list) == static_cast<int>(listed),
            L"one row per voice of the catalogue (" + std::to_wstring(listed) + L")");
    t.check(ListView_GetNextItem(list, -1, LVNI_SELECTED) >= 0, L"a voice row is selected");
    const std::wstring active_name = voice_name_in(ctx.model_dir, d->voice.active_id());
    t.check(!active_name.empty() && d->voice.active_name() == active_name && row_with_text(list, active_name + L" (active)") >= 0,
            L"the active voice is marked: its row says " + active_name + L" (active)");
    t.check(window_text(voice_page) == L"Voice" && window_text(text_page) == L"Speech text", L"the pages are named for screen readers: Voice, Speech text");

    t.check(msaa_name(list, CHILDID_SELF).starts_with(L"Voices"), L"the voices list is named for screen readers by its label: " + msaa_name(list, CHILDID_SELF));

    const std::vector<HWND> voice_order = enabled_controls(dlg, voice_page, {
        IDC_TABS, IDC_VOICE_LIST, IDC_USE_VOICE, IDC_TEST_VOICE, IDC_ADD_VOICE, IDC_REMOVE_VOICE, IDC_REFRESH,
        IDC_SPEED, IDC_SPEED_RESET, IDC_BOOST, IDC_BOOST_RESET, IDC_PAUSE, IDC_QUICK_START,
        IDC_TEST_TEXT, IDC_SPEAK, IDC_STOP, IDC_DEFAULT_VOICE, IDOK, IDCANCEL, IDC_APPLY});
    const std::vector<HWND> voice_cycle = tab_cycle(dlg);
    t.check(voice_cycle == voice_order, L"Tab visits the tab strip, the Voice page, then the rest:" + control_ids(voice_cycle));
    check_button_rows(dlg, voice_page, t);
    check_voice_list(dlg, d->voice, ctx, t);

    // Whatever the real keyboard holds meanwhile (the user may type while the suite runs) is no part of the press: here
    // Alt, held in this thread's key state, which the filter would take for Ctrl+Alt+Tab.
    BYTE live[256] = {};
    GetKeyboardState(live);
    BYTE held[256];
    std::copy(std::begin(live), std::end(live), std::begin(held));
    held[VK_MENU] = held[VK_LMENU] = 0x80;
    SetKeyboardState(held);
    press_with_ctrl(list, VK_TAB, false);
    SetKeyboardState(live);
    t.check(TabCtrl_GetCurSel(tabs) == 1 && has_style(text_page, WS_VISIBLE) && !has_style(voice_page, WS_VISIBLE),
            L"Ctrl+Tab shows the Speech text page (with Alt held on the keyboard meanwhile)");
    const std::vector<HWND> text_order = enabled_controls(dlg, text_page, {
        IDC_TABS, IDC_REPL_LIST, IDC_REPL_ADD, IDC_REPL_EDIT, IDC_REPL_REMOVE, IDC_CENSOR_ENABLE, IDC_CENSOR_WORD,
        IDC_CENSOR_EDITLIST, IDC_LINKS, IDC_BIAS, IDC_NUMBERS, IDC_SYMBOLS, IDC_SYMBOL_REPEATS, IDC_LETTERS, IDC_LONG_WORDS,
        IDC_LONG_WORD_LIMIT,
        IDC_TEST_TEXT, IDC_SPEAK, IDC_STOP, IDC_DEFAULT_VOICE, IDOK, IDCANCEL, IDC_APPLY});
    const std::vector<HWND> text_cycle = tab_cycle(dlg);
    t.check(text_cycle == text_order, L"Tab visits the tab strip, the Speech text page, then the rest:" + control_ids(text_cycle));
    press_with_ctrl(GetDlgItem(text_page, IDC_REPL_LIST), VK_TAB, true);
    t.check(TabCtrl_GetCurSel(tabs) == 0 && has_style(voice_page, WS_VISIBLE) && !has_style(text_page, WS_VISIBLE),
            L"Ctrl+Shift+Tab shows the Voice page again");

    t.check(!IsWindowEnabled(GetDlgItem(dlg, IDC_APPLY)), L"Apply is disabled while nothing changed");
    click(dlg, IDC_APPLY);
    t.check(!key_exists(ctx.settings_key) && !file_exists(ctx.lexicon_path), L"Apply with nothing changed writes nothing");

    SendDlgItemMessageW(voice_page, IDC_SPEED, TBM_SETPOS, TRUE, 4);
    SetDlgItemInt(voice_page, IDC_PAUSE, 123, FALSE);
    SendDlgItemMessageW(voice_page, IDC_BOOST, TBM_SETPOS, TRUE, 150);
    const bool quick_listed = ComboBox_GetCount(GetDlgItem(voice_page, IDC_QUICK_START)) == 3 &&
                              ComboBox_GetCurSel(GetDlgItem(voice_page, IDC_QUICK_START)) == 1;   // Balanced, the default
    ComboBox_SetCurSel(GetDlgItem(voice_page, IDC_QUICK_START), 2);
    t.check(IsWindowEnabled(GetDlgItem(dlg, IDC_APPLY)) != FALSE, L"a change enables Apply");
    click(dlg, IDC_APPLY);
    const UserSettings stored = load_user_settings(ctx.settings_key.c_str());
    t.check(stored.speed == 4 && stored.sentence_pause_ms == 123 && stored.volume_boost == 150 && quick_listed && stored.quick_start == 2,
            L"Apply stores speed 4, pause 123 ms, boost 150 %, Quick start Fastest (three levels listed, Balanced shown at first)");
    t.check(!stored.active_voice.empty() && stored.active_voice == d->voice.active_id(), L"Apply stores the active voice");
    t.check(!file_exists(ctx.lexicon_path), L"unchanged speech text rules are not written");
    t.check(!IsWindowEnabled(GetDlgItem(dlg, IDC_APPLY)), L"Apply is disabled again after applying");

    // Debug has no control (README): what the user sets in the registry while the window is open survives an Apply.
    for (const DWORD debug : {1u, 0u}) {
        RegSetKeyValueW(HKEY_CURRENT_USER, ctx.settings_key.c_str(), L"Debug", REG_DWORD, &debug, sizeof debug);
        SendDlgItemMessageW(voice_page, IDC_SPEED, TBM_SETPOS, TRUE, debug ? 5 : 6);
        click(dlg, IDC_APPLY);
        const UserSettings kept = load_user_settings(ctx.settings_key.c_str());
        t.check(kept.debug == (debug != 0) && kept.speed == (debug ? 5 : 6) && !IsWindowEnabled(GetDlgItem(dlg, IDC_APPLY)),
                L"Debug set to " + std::to_wstring(debug) + L" in the registry while the window is open stays so when Apply stores another setting");
    }

    // Enter on a focused page button: IsDialogMessage sends the button's BN_CLICKED to the main dialog, not to the page.
    SendDlgItemMessageW(voice_page, IDC_SPEED, TBM_SETPOS, TRUE, 4);
    SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDC_SPEED_RESET, BN_CLICKED), reinterpret_cast<LPARAM>(GetDlgItem(voice_page, IDC_SPEED_RESET)));
    t.check(SendDlgItemMessageW(voice_page, IDC_SPEED, TBM_GETPOS, 0, 0) == 0,
            L"Enter on a page button reaches its page: Reset's BN_CLICKED sent to the main dialog sets speed 0");

    SetDlgItemTextW(dlg, IDC_TEST_TEXT, L"");   // no sentence: Speak applies, then asks for one and plays nothing
    click(dlg, IDC_SPEAK);
    t.check(load_user_settings(ctx.settings_key.c_str()).speed == 0 && !IsWindowEnabled(GetDlgItem(dlg, IDC_APPLY)) &&
                window_text(GetDlgItem(dlg, IDC_STATUS)) == L"Type a sentence to speak first.",
            L"Speak applies the pages first: speed 0 stored");
    SetDlgItemTextW(dlg, IDC_STATUS, L"");
    SetDlgItemTextW(dlg, IDC_TEST_TEXT, L"   ");   // only spaces: the same, as Test voice does
    click(dlg, IDC_SPEAK);
    t.check(window_text(GetDlgItem(dlg, IDC_STATUS)) == L"Type a sentence to speak first.", L"Speak with a sentence of spaces asks for one");

    const Replacement added{L"KokoroSelfTest", L"kokoro self test", true};
    d->text.add_replacement(added);
    click(dlg, IDC_APPLY);
    t.check(has_replacement(ctx.lexicon_path, added), L"a replacement added as the Add dialog does reaches the lexicon file");

    SendDlgItemMessageW(voice_page, IDC_SPEED, TBM_SETPOS, TRUE, -3);
    const Replacement cancelled{L"KokoroCancelled", L"cancelled", true};
    d->text.add_replacement(cancelled);
    click(dlg, IDCANCEL);   // the self-test's window is destroyed here (d is gone)
    t.check(!IsWindow(dlg), L"Cancel closes the window");
    t.check(load_user_settings(ctx.settings_key.c_str()).speed == 0 && !has_replacement(ctx.lexicon_path, cancelled), L"Cancel writes nothing");

    if (IsWindow(dlg)) DestroyWindow(dlg);
    check_missing_voice(instance, ctx, t);
    check_voice_tab(instance, ctx, t);
    check_symbols_box(instance, ctx, t);
    check_symbol_repeats_box(instance, ctx, t);
    check_filter_boxes(instance, ctx, t);
    check_bias_box(instance, ctx, t);
    check_roman_switch_kept(instance, ctx, t);
    check_theme(instance, ctx, t);
    delete_user_settings(ctx.settings_key.c_str());
    DeleteFileW(ctx.lexicon_path.c_str());
    t.check(!key_exists(ctx.settings_key) && !file_exists(ctx.lexicon_path), L"the test settings and rules are deleted");
    t.line(t.failures ? L"FAILED (" + std::to_wstring(t.failures) + L" checks)" : std::wstring(L"passed"));
    return t.failures ? 1 : 0;
}

void enable_control(HWND control, bool enable) {
    if (!control || (IsWindowEnabled(control) != FALSE) == enable) return;
    if (!enable && GetFocus() == control) {
        const HWND root = GetAncestor(control, GA_ROOT);
        const HWND next = GetNextDlgTabItem(root, control, FALSE);
        if (next && next != control) SendMessageW(root, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(next), TRUE);
    }
    EnableWindow(control, enable);
}

namespace {
void annotate(HWND control, const MSAAPROPID& property, const wchar_t* text) {
    IAccPropServices* services = nullptr;
    if (FAILED(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&services)))) return;
    services->SetHwndPropStr(control, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, property, text);
    services->Release();
}
} // namespace

void set_accessible_name(HWND control, const wchar_t* name) { annotate(control, PROPID_ACC_NAME, name); }
void set_accessible_value(HWND control, const wchar_t* value) { annotate(control, PROPID_ACC_VALUE, value); }

void make_live_region(HWND control) {
    IAccPropServices* services = nullptr;
    if (FAILED(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&services)))) return;
    VARIANT value;
    VariantInit(&value);
    value.vt = VT_I4;
    value.lVal = Polite;
    services->SetHwndProp(control, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, LiveSetting_Property_GUID, value);
    services->Release();
}

void add_list_column(HWND list, int index, const wchar_t* title, int width) {
    LVCOLUMNW column{};
    column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    column.pszText = const_cast<LPWSTR>(title);
    column.cx = MulDiv(width, static_cast<int>(GetDpiForWindow(list)), 96);
    column.iSubItem = index;
    ListView_InsertColumn(list, index, &column);
}

std::wstring window_text(HWND window) {
    const int length = GetWindowTextLengthW(window);
    if (length <= 0) return {};
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    text.resize(static_cast<size_t>(std::max(0, GetWindowTextW(window, text.data(), length + 1))));
    return text;
}

} // namespace kokoro_sapi::settings
