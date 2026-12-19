// The Voice tab of the settings window (spec 3.3, 3.3b): the voices of the catalogue (sortable by each column, by
// language at first), the active one named above the list; speed, volume boost, sentence pause; Test voice, Add voice, Remove voice, Refresh.
#include "voice_page.h"
#include <commctrl.h>
#include <commdlg.h>
#include <windowsx.h>
#include <algorithm>
#include <cwchar>
#include <iterator>
#include <utility>
#include "main_dialog.h"
#include "paths.h"
#include "rate_map.h"
#include "resource.h"
#include "text_split.h"
#include "theme.h"
#include "utf.h"

namespace kokoro_sapi::settings {

namespace {
constexpr int kMaxPauseMs = 5000;
constexpr UINT kTestDone = WM_APP + 3;   // posted by Test voice's thread as its last act (wParam: the test's generation)
constexpr UINT kJobDone = WM_APP + 4;    // posted by Add voice's or Remove voice's thread as its last act
constexpr wchar_t kNoVoices[] = L"No voices found: the voice catalogue (model\\voices.json) is missing or damaged. Please reinstall Kokoro TTS.";
constexpr wchar_t kVoiceMissing[] = L"The selected voice is not in the catalogue; pick one and press Use selected voice.";

bool same_id(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

int trackbar_pos(HWND trackbar) { return static_cast<int>(SendMessageW(trackbar, TBM_GETPOS, 0, 0)); }
void set_trackbar_pos(HWND trackbar, int pos) { SendMessageW(trackbar, TBM_SETPOS, TRUE, pos); }
void set_trackbar_range(HWND trackbar, int low, int high, int tick, int page) {
    SendMessageW(trackbar, TBM_SETRANGEMIN, FALSE, low);
    SendMessageW(trackbar, TBM_SETRANGEMAX, TRUE, high);
    if (tick) SendMessageW(trackbar, TBM_SETTICFREQ, tick, 0);
    SendMessageW(trackbar, TBM_SETPAGESIZE, 0, page);
}

// "Normal", "1.6× faster", "1.6× slower": the factor against the voice's own pace (rate_map.h). `times` stands
// between the number and the word: "×" on screen, " times" for screen readers.
std::wstring speed_text(int speed, const wchar_t* times) {
    if (speed == 0) return L"Normal";
    const float factor = speed_factor(speed);
    wchar_t number[16];
    std::swprintf(number, std::size(number), L"%.1f", static_cast<double>(speed > 0 ? factor : 1.0f / factor));
    return number + std::wstring(times) + (speed > 0 ? L" faster" : L" slower");
}

std::wstring boost_text(int percent) { return percent == 0 ? std::wstring(L"Off") : std::to_wstring(percent) + L"%"; }

} // namespace

HWND VoicePage::create(HINSTANCE instance, HWND parent, const DialogContext& ctx, Events events) {
    ctx_ = &ctx;
    events_ = std::move(events);
    return CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_PAGE_VOICE), parent, proc, reinterpret_cast<LPARAM>(this));
}

INT_PTR CALLBACK VoicePage::proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    try {
        if (message == WM_INITDIALOG) {
            auto* page = reinterpret_cast<VoicePage*>(lparam);
            SetWindowLongPtrW(hwnd, DWLP_USER, lparam);
            page->hwnd_ = hwnd;
            page->init_controls();
            return FALSE;   // the main dialog decides where the focus goes (and applies the theme to the page)
        }
        INT_PTR themed = 0;
        switch (message) {   // the dark theme paints the page's controls (theme.h); light mode keeps the defaults
            case WM_CTLCOLORDLG:
            case WM_CTLCOLORSTATIC:
            case WM_CTLCOLORBTN:
            case WM_CTLCOLOREDIT:
            case WM_CTLCOLORLISTBOX: return theme::on_ctlcolor(hwnd, message, wparam, lparam, &themed) ? themed : FALSE;
            case WM_NOTIFY:   // custom draw: the trackbars, the check box and the voices list's rows
                if (theme::on_notify(hwnd, lparam, &themed)) {
                    SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, themed);
                    return TRUE;
                }
                break;
            default: break;
        }
        auto* page = reinterpret_cast<VoicePage*>(GetWindowLongPtrW(hwnd, DWLP_USER));
        if (!page) return FALSE;
        switch (message) {
            case WM_COMMAND: return page->on_command(LOWORD(wparam), HIWORD(wparam));
            case WM_NOTIFY:   // one the page does not answer is left to DefDlgProc (0), whatever a custom draw left in
                              // DWLP_MSGRESULT; the ones it handles answer 0, set after the handler, which may paint
                if (!page->on_notify(reinterpret_cast<const NMHDR*>(lparam))) return FALSE;
                SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, 0);
                return TRUE;
            case WM_HSCROLL: page->on_scroll(reinterpret_cast<HWND>(lparam)); return TRUE;
            case kTestDone: page->on_test_done(wparam); return TRUE;
            case kJobDone: page->on_job_done(); return TRUE;
            case WM_DESTROY: page->tester_.stop(); page->job_.stop(); return FALSE;   // quietly: no status line while the window goes
            default: break;
        }
    } catch (...) {   // nothing may unwind into the dialog manager
    }
    return FALSE;
}

void VoicePage::init_controls() {
    const HWND list = item(IDC_VOICE_LIST);
    ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_LABELTIP);
    add_list_column(list, 0, L"Voice", 150);   // room for "Isabella (active)"
    add_list_column(list, 1, L"Language", 170);
    add_list_column(list, 2, L"Gender", 70);
    add_list_column(list, 3, L"Quality", 70);
    set_trackbar_range(item(IDC_SPEED), -kSpeedMax, kSpeedMax, 5, 5);   // arrows 0.1x, Page Up/Down 0.5x
    set_trackbar_range(item(IDC_BOOST), 0, 200, 25, 10);
    // QuickStart's levels (settings.h), in their order: how soon a Speak starts to sound.
    for (const wchar_t* level : {L"Off: the whole first sentence first", L"Balanced: start after a few words", L"Fastest: start at once"})
        ComboBox_AddString(item(IDC_QUICK_START), level);
    SendMessageW(item(IDC_PAUSE_SPIN), UDM_SETRANGE32, 0, kMaxPauseMs);
    Edit_LimitText(item(IDC_PAUSE), 4);
}

void VoicePage::load(std::vector<std::wstring>& problems) {
    std::vector<std::wstring> catalogue_problems;
    reload_catalogue(catalogue_problems);
    const UserSettings stored = load_user_settings(ctx_->settings_key.c_str());
    active_id_ = stored.active_voice.empty() ? ctx_->default_voice : stored.active_voice;
    saved_ = stored;
    saved_.active_voice = active_id_;   // empty means the token's default voice: the same voice, so nothing to apply
    if (voices_.empty()) {
        problems.push_back(kNoVoices);   // first: the status line starts with it
        problems.insert(problems.end(), catalogue_problems.begin(), catalogue_problems.end());
    } else if (!find(active_id_)) {
        problems.push_back(kVoiceMissing);
        // The voice the engine speaks with then (speak.cpp, prepare): the token's default voice, else the catalogue's.
        active_id_ = find(ctx_->default_voice) ? ctx_->default_voice : catalogue_.default_voice;
    }
    set_trackbar_pos(item(IDC_SPEED), stored.speed);
    set_trackbar_pos(item(IDC_BOOST), stored.volume_boost);
    SetDlgItemInt(hwnd_, IDC_PAUSE, static_cast<UINT>(stored.sentence_pause_ms), FALSE);
    ComboBox_SetCurSel(item(IDC_QUICK_START), stored.quick_start);
    fill_list(active_id_);
    show_speed();
    show_boost();
}

void VoicePage::reload_catalogue(std::vector<std::wstring>& problems) {
    VoiceCatalogue fresh;
    std::string error;
    if (load_voice_catalogue(catalogue_path(ctx_->model_dir), fresh, error)) {
        catalogue_ = std::move(fresh);
    } else {
        catalogue_ = VoiceCatalogue{};
        problems.push_back(L"The voice catalogue could not be read: " + to_utf16(error) + L".");
    }
    voices_ = list_voices(catalogue_);
}

std::wstring VoicePage::files_problem() const {
    if (voices_.empty()) return kNoVoices;
    return find(active_id_) ? std::wstring() : std::wstring(kVoiceMissing);
}

UserSettings VoicePage::read() const {
    UserSettings s = saved_;   // what the page does not edit (Debug) stays as it was read
    s.active_voice = active_id_;
    s.speed = trackbar_pos(item(IDC_SPEED));
    s.volume_boost = trackbar_pos(item(IDC_BOOST));
    BOOL ok = FALSE;
    const UINT pause = GetDlgItemInt(hwnd_, IDC_PAUSE, &ok, FALSE);
    if (ok) s.sentence_pause_ms = static_cast<int>(std::min<UINT>(pause, kMaxPauseMs));   // blank: as stored
    const int quick = ComboBox_GetCurSel(item(IDC_QUICK_START));
    if (quick >= 0) s.quick_start = quick;
    return s;
}

bool VoicePage::apply(std::wstring& error) {
    UserSettings s = read();
    if (s == saved_) return true;
    s.debug = load_user_settings(ctx_->settings_key.c_str()).debug;   // set by hand, perhaps since the window opened (README)
    if (!save_user_settings(s, ctx_->settings_key.c_str())) {
        error = L"The voice settings could not be saved (HKEY_CURRENT_USER\\" + ctx_->settings_key + L").";
        return false;
    }
    saved_ = s;
    return true;
}

INT_PTR VoicePage::on_command(int id, int code) {
    switch (id) {
        case IDC_USE_VOICE: use_selected(); break;
        case IDC_TEST_VOICE: test_selected(); break;
        case IDC_ADD_VOICE: add_voice(); break;
        case IDC_REMOVE_VOICE: remove_selected(); break;
        case IDC_REFRESH: refresh(); break;
        case IDC_SPEED_RESET:
            set_trackbar_pos(item(IDC_SPEED), 0);
            show_speed();
            events_.changed();
            break;
        case IDC_BOOST_RESET:
            set_trackbar_pos(item(IDC_BOOST), 100);
            show_boost();
            events_.changed();
            break;
        case IDC_QUICK_START:
            if (code == CBN_SELCHANGE) events_.changed();
            break;
        case IDC_PAUSE:
            if (code == EN_CHANGE) {
                events_.changed();
            } else if (code == EN_KILLFOCUS) {   // show what will be stored: blank or too large text becomes the value
                BOOL ok = FALSE;
                const UINT shown = GetDlgItemInt(hwnd_, IDC_PAUSE, &ok, FALSE);
                const int value = read().sentence_pause_ms;
                if (!ok || shown != static_cast<UINT>(value)) SetDlgItemInt(hwnd_, IDC_PAUSE, static_cast<UINT>(value), FALSE);
            }
            break;
        default: return FALSE;
    }
    return TRUE;
}

// TRUE for the notifications handled here (their answer is ignored); any other is not answered.
INT_PTR VoicePage::on_notify(const NMHDR* header) {
    if (header->idFrom != IDC_VOICE_LIST) return FALSE;
    if (header->code == LVN_ITEMCHANGED) {
        if (reinterpret_cast<const NMLISTVIEW*>(header)->uChanged & LVIF_STATE) {
            update_buttons();
            const int selected = selected_index();
            if (selected >= 0 && selected != offered_row_ && events_.offer_sample) {   // the Test group's sentence follows the voice's language
                offered_row_ = selected;
                events_.offer_sample(sample_sentence(voices_[static_cast<size_t>(selected)].info.language));
            }
        }
        return TRUE;
    }
    if (header->code == LVN_COLUMNCLICK) {
        const int column = reinterpret_cast<const NMLISTVIEW*>(header)->iSubItem;
        if (column >= 0 && column <= 3) sort_by(static_cast<VoiceColumn>(column));
        return TRUE;
    }
    if (header->code == NM_DBLCLK) {
        if (reinterpret_cast<const NMITEMACTIVATE*>(header)->iItem >= 0) use_selected();
        return TRUE;
    }
    return FALSE;
}

void VoicePage::on_scroll(HWND control) {
    const int id = GetDlgCtrlID(control);
    if (id == IDC_SPEED) show_speed();
    else if (id == IDC_BOOST) show_boost();
    else return;
    events_.changed();
}

std::wstring VoicePage::list_name(const ListedVoice& voice) const {
    return same_id(voice.info.id, active_id_) ? voice.info.name + L" (active)" : voice.info.name;
}

void VoicePage::sort_by(VoiceColumn column) {
    sort_ascending_ = column == sort_column_ ? !sort_ascending_ : true;
    sort_column_ = column;
    const int selected = selected_index();
    const std::wstring keep = selected >= 0 ? voices_[static_cast<size_t>(selected)].info.id : active_id_;
    sort_voices(voices_, sort_column_, sort_ascending_);
    fill_list(keep);
}

// The header's arrow on the column the list is sorted by (HDF_SORTUP / HDF_SORTDOWN), none on the others.
void VoicePage::show_sort_arrow() {
    const HWND header = ListView_GetHeader(item(IDC_VOICE_LIST));
    for (int i = 0; i < Header_GetItemCount(header); ++i) {
        HDITEMW column{};
        column.mask = HDI_FORMAT;
        Header_GetItem(header, i, &column);
        column.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (i == static_cast<int>(sort_column_)) column.fmt |= sort_ascending_ ? HDF_SORTUP : HDF_SORTDOWN;
        Header_SetItem(header, i, &column);
    }
}

void VoicePage::fill_list(const std::wstring& select_id) {
    const HWND list = item(IDC_VOICE_LIST);
    offered_row_ = -1;   // rows move: the selection below offers its voice's sample again (the same one, unless the voice changed)
    ListView_DeleteAllItems(list);
    show_sort_arrow();
    int select = -1, active = -1;
    for (size_t i = 0; i < voices_.size(); ++i) {
        const ListedVoice& v = voices_[i];
        const std::wstring name = list_name(v);
        LVITEMW row{};
        row.mask = LVIF_TEXT;
        row.iItem = static_cast<int>(i);
        row.pszText = const_cast<LPWSTR>(name.c_str());
        const int index = ListView_InsertItem(list, &row);
        ListView_SetItemText(list, index, 1, const_cast<LPWSTR>(v.language_label.c_str()));
        ListView_SetItemText(list, index, 2, const_cast<LPWSTR>(v.gender_label.c_str()));
        ListView_SetItemText(list, index, 3, const_cast<LPWSTR>(v.quality_label.c_str()));
        if (same_id(v.info.id, select_id)) select = index;
        if (same_id(v.info.id, active_id_)) active = index;
    }
    if (select < 0) select = active;   // the voice to select is gone: the active voice, else the first row
    if (select < 0 && !voices_.empty()) select = 0;
    if (select >= 0) {
        ListView_SetItemState(list, select, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(list, select, FALSE);
    }
    mark_active();
    update_buttons();
}

// The "(active)" marker follows active_id_ without rebuilding the list (a screen reader keeps its place), and the line
// above the list names the active voice whatever row is in view.
void VoicePage::mark_active() {
    const HWND list = item(IDC_VOICE_LIST);
    for (size_t i = 0; i < voices_.size(); ++i) {
        const std::wstring name = list_name(voices_[i]);
        ListView_SetItemText(list, static_cast<int>(i), 0, const_cast<LPWSTR>(name.c_str()));
    }
    const ListedVoice* active = find(active_id_);
    const std::wstring line = active ? L"Active voice: " + active->info.name + L", " + active->language_label : std::wstring();
    SetDlgItemTextW(hwnd_, IDC_ACTIVE_VOICE, line.c_str());
}

// The value label beside each trackbar, and the same words as the trackbar's accessible value: on its own a trackbar
// reports its position as a percentage of its range ("50" for Normal speed and for a 100 % boost).
void VoicePage::show_speed() {
    const int speed = trackbar_pos(item(IDC_SPEED));
    SetDlgItemTextW(hwnd_, IDC_SPEED_VALUE, speed_text(speed, L"×").c_str());
    set_accessible_value(item(IDC_SPEED), speed_text(speed, L" times").c_str());
}

void VoicePage::show_boost() {
    const std::wstring text = boost_text(trackbar_pos(item(IDC_BOOST)));
    SetDlgItemTextW(hwnd_, IDC_BOOST_VALUE, text.c_str());
    set_accessible_value(item(IDC_BOOST), text.c_str());
}

void VoicePage::update_buttons() {
    const int selected = selected_index();
    enable_control(item(IDC_USE_VOICE), selected >= 0);
    enable_control(item(IDC_TEST_VOICE), selected >= 0);
    enable_control(item(IDC_ADD_VOICE), !job_.running());
    enable_control(item(IDC_REMOVE_VOICE), !job_.running() && selected >= 0 && voices_[static_cast<size_t>(selected)].info.added());
}

void VoicePage::use_selected() {
    const int selected = selected_index();
    if (selected < 0) return;
    active_id_ = voices_[static_cast<size_t>(selected)].info.id;
    mark_active();
    update_buttons();
    events_.changed();
    events_.status(L"Active voice: " + active_name() + L". OK or Apply saves it.");
}

std::wstring VoicePage::active_name() const {
    const ListedVoice* v = find(active_id_);
    return v ? v->info.name : active_id_;
}

// Test voice (spec 3.3b): the Test group's sentence (the selected voice's sample sentence unless the user typed one),
// spoken as typed with the selected voice and the page's values as
// they stand, straight through the host. The main dialog ends a Speak first (events_.test_sentence).
void VoicePage::test_selected() {
    const int selected = selected_index();
    if (selected < 0) return;
    const std::wstring sentence = events_.test_sentence ? events_.test_sentence() : std::wstring();
    if (std::all_of(sentence.begin(), sentence.end(), [](wchar_t c) { return is_text_space(c); })) {   // empty, or only spaces
        events_.status(L"Type a sentence to speak first.");
        return;
    }
    const ListedVoice& v = voices_[static_cast<size_t>(selected)];
    const UserSettings s = read();
    VoiceTestRequest request;
    request.where.host_exe = join_path(join_path(ctx_->install_dir, L"bin"), L"KokoroSapiHost.exe");
    request.where.model_dir = ctx_->model_dir;
    request.where.espeak_data = join_path(ctx_->install_dir, L"espeak-ng-data");
    request.where.pipe_override = ctx_->test_pipe;
    request.where.idle_seconds = ctx_->test_idle_seconds;
    request.voice_id = to_utf8(v.info.id);
    request.text = sentence;
    request.language = v.info.language;
    request.speed = kokoro_speed(s.speed, 0);
    request.gain = static_cast<float>(s.volume_boost) / 100.0f;
    request.sentence_pause_ms = s.sentence_pause_ms;
    request.play = !ctx_->selftest;
    testing_name_ = v.info.name;
    if (!tester_.start(request, hwnd_, kTestDone)) {
        events_.status(L"The test of " + testing_name_ + L" failed: the test could not be started.");
        return;
    }
    events_.status(L"Testing " + testing_name_ + L"...");
}

void VoicePage::on_test_done(WPARAM generation) {
    if (!tester_.running() || generation != tester_.generation()) return;   // a test stopped meanwhile
    const VoiceTester::Result r = tester_.finish();
    last_test_samples_ = r.samples;
    switch (r.outcome) {
        case VoiceTester::Outcome::Finished: events_.status(L"Test of " + testing_name_ + L" finished."); break;
        case VoiceTester::Outcome::Stopped: events_.status(L"Test stopped."); break;
        case VoiceTester::Outcome::StartFailed:
            events_.status(L"The voice " + testing_name_ + L" could not start: " + r.error + L". Check the logs in %LOCALAPPDATA%\\Kokoro TTS\\logs.");
            break;
        case VoiceTester::Outcome::PlayFailed: events_.status(L"The test could not play: " + r.error + L"."); break;
        case VoiceTester::Outcome::Failed: events_.status(L"The test of " + testing_name_ + L" failed: " + r.error + L"."); break;
    }
}

void VoicePage::stop_test() {
    if (!tester_.running()) return;
    tester_.stop();
    events_.status(L"Test stopped.");
}

// Add voice: the zip is looked at here, where a question can be asked; the rest is the job's (added_voices.h).
void VoicePage::add_voice() {
    if (job_.running()) return;
    const HWND owner = GetAncestor(hwnd_, GA_ROOT);
    std::wstring path(32768, L'\0');
    OPENFILENAMEW open{};
    open.lStructSize = sizeof open;
    open.hwndOwner = owner;
    open.lpstrFilter = L"Kokoro voices (*.zip)\0*.zip\0All files\0*.*\0";
    open.lpstrFile = path.data();
    open.nMaxFile = static_cast<DWORD>(path.size());
    open.lpstrTitle = L"Add a voice made with Kokoro Voice Trainer";
    open.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&open)) return;
    path.resize(std::wcslen(path.c_str()));
    std::wstring error;
    const std::wstring id = voice_in_zip(path, error);
    const ListedVoice* same = id.empty() ? nullptr : find(id);
    if (same && !same->info.added()) error = L"Kokoro TTS already has a voice of its own named " + id + L".";
    if (!error.empty()) {
        MessageBoxW(owner, error.c_str(), L"Add voice", MB_OK | MB_ICONWARNING);
        return;
    }
    if (same && MessageBoxW(owner, (L"The voice " + same->info.name + L" is already there. Replace it?").c_str(), L"Add voice",
                            MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    if (!job_.add(path, id, join_path(join_path(ctx_->install_dir, L"bin"), L"KokoroSapiHost.exe"), hwnd_, kJobDone)) {
        events_.status(L"The voice could not be added: the work could not be started.");
        return;
    }
    update_buttons();
    events_.status(L"Adding " + added_voice(id, {}).name + L"... Windows will ask for permission.");
}

void VoicePage::remove_selected() {
    const int selected = selected_index();
    if (job_.running() || selected < 0) return;
    const VoiceInfo voice = voices_[static_cast<size_t>(selected)].info;
    if (!voice.added()) return;
    if (MessageBoxW(GetAncestor(hwnd_, GA_ROOT), (L"Remove the voice " + voice.name + L"? Its files in\n" + voice.folder + L"\nare deleted.").c_str(),
                    L"Remove voice", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
        return;
    if (tester_.running()) stop_test();   // it may be this voice's
    if (!job_.remove(voice.id, hwnd_, kJobDone)) {
        events_.status(L"The voice could not be removed: the work could not be started.");
        return;
    }
    update_buttons();
    events_.status(L"Removing " + voice.name + L"... Windows will ask for permission.");
}

void VoicePage::on_job_done() {
    if (!job_.running()) return;
    const VoiceJob::Result r = job_.finish();
    const std::wstring name = added_voice(job_.id(), {}).name;
    const int selected = selected_index();
    const std::wstring keep = selected >= 0 ? voices_[static_cast<size_t>(selected)].info.id : active_id_;
    std::vector<std::wstring> problems;
    reload_catalogue(problems);
    const bool active_gone = !voices_.empty() && !find(active_id_);
    if (active_gone) active_id_ = find(ctx_->default_voice) ? ctx_->default_voice : catalogue_.default_voice;   // as the engine does
    fill_list(r.ok && job_.adding() ? job_.id() : keep);
    events_.changed();
    if (!r.ok) {
        events_.status(!r.error.empty() ? r.error : name + (job_.adding() ? L" was not added." : L" was not removed."));
    } else if (job_.adding()) {
        events_.status(name + L" was added. Press Use selected voice, then OK, to speak with it.");
    } else {
        events_.status(name + L" was removed." + (active_gone ? L" The active voice is now " + active_name() + L"." : std::wstring()));
    }
}

// Refresh (spec 3.3b): the voice catalogue read again, the selection kept on the same voice when it is still there
// (else the active voice, else the first row); the active voice itself does not change.
void VoicePage::refresh() {
    const int selected = selected_index();
    const std::wstring keep = selected >= 0 ? voices_[static_cast<size_t>(selected)].info.id : active_id_;
    std::vector<std::wstring> problems;
    reload_catalogue(problems);
    fill_list(keep);
    events_.changed();
    std::wstring line = voices_.empty() ? (problems.empty() ? std::wstring(kNoVoices) : problems.front())
                        : voices_.size() == 1 ? std::wstring(L"1 voice installed.")
                                              : std::to_wstring(voices_.size()) + L" voices installed.";
    if (!voices_.empty() && !find(active_id_)) line += L" " + std::wstring(kVoiceMissing);
    events_.status(line);
}

int VoicePage::selected_index() const {
    const int row = ListView_GetNextItem(item(IDC_VOICE_LIST), -1, LVNI_SELECTED);
    return row >= 0 && static_cast<size_t>(row) < voices_.size() ? row : -1;
}

const ListedVoice* VoicePage::find(const std::wstring& id) const {
    const auto it = std::find_if(voices_.begin(), voices_.end(), [&](const ListedVoice& v) { return same_id(v.info.id, id); });
    return it == voices_.end() ? nullptr : &*it;
}

} // namespace kokoro_sapi::settings
