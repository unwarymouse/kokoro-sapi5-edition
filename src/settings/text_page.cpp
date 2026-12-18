// The Speech text tab of the settings window (spec 3.4a) and its two small dialogs: Replacement and Swear words.
#include "text_page.h"
#include <commctrl.h>
#include <windowsx.h>
#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <utility>
#include "bias.h"
#include "lexicon.h"
#include "main_dialog.h"
#include "resource.h"
#include "theme.h"
#include "utf.h"

namespace kokoro_sapi::settings {

namespace {
// IDC_LINKS, in order.
constexpr LinkMode kLinkModes[] = {LinkMode::Site, LinkMode::Link, LinkMode::Skip, LinkMode::Full};
constexpr const wchar_t* kLinkNames[] = {L"Say the site name", L"Say 'link'", L"Skip links", L"Read in full"};

std::wstring trim(const std::wstring& text) {
    const size_t first = text.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) return {};
    return text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
}

std::wstring censor_word_or_default(const std::wstring& text) {
    const std::wstring word = trim(text);
    return word.empty() ? std::wstring(L"bleep") : word;
}

bool same_text(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// In any order, as load_lexicon compares a list with the default one.
bool same_words(std::vector<std::wstring> a, std::vector<std::wstring> b) {
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    return a == b;
}

std::wstring join_lines(const std::vector<std::wstring>& words) {
    std::wstring text;
    for (const std::wstring& w : words) text += w + L"\r\n";
    return text;
}

std::vector<std::wstring> split_lines(const std::wstring& text) {
    std::vector<std::wstring> words;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find_first_of(L"\r\n", start);
        if (end == std::wstring::npos) end = text.size();
        if (std::wstring word = trim(text.substr(start, end - start)); !word.empty()) words.push_back(std::move(word));
        start = end + 1;
    }
    return words;
}

// IDD_REPLACEMENT edits the Replacement at lParam; OK is enabled while both boxes hold text.
void update_replacement_ok(HWND dialog) {
    const bool complete = !trim(window_text(GetDlgItem(dialog, IDC_REPL_FROM))).empty() &&
                          !trim(window_text(GetDlgItem(dialog, IDC_REPL_TO))).empty();
    EnableWindow(GetDlgItem(dialog, IDOK), complete);
}

// The dark theme's messages for the page and the Replacement and Swear words dialogs (theme.h): true with *result when
// handled.
bool theme_message(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, INT_PTR* result) {
    switch (message) {
        case WM_CTLCOLORDLG:
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: return theme::on_ctlcolor(hwnd, message, wparam, lparam, result);
        case WM_NOTIFY:
            if (!theme::on_notify(hwnd, lparam, result)) return false;
            SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, *result);
            *result = TRUE;
            return true;
        default: return false;
    }
}

// What only a top-level window receives, for the Replacement and Swear words dialogs: Windows switched between light and
// dark apps, High Contrast or the system colours changed. The dialog proceeds as before.
void theme_broadcast(HWND hwnd, UINT message, LPARAM lparam) {
    if (message == WM_SETTINGCHANGE) theme::on_setting_change(hwnd, lparam);
    else if (message == WM_SYSCOLORCHANGE) theme::on_syscolor_change(hwnd);   // passed on to the controls
}

INT_PTR CALLBACK replacement_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    try {
        if (message == WM_INITDIALOG) {
            SetWindowLongPtrW(hwnd, DWLP_USER, lparam);
            const auto* value = reinterpret_cast<const Replacement*>(lparam);
            SetDlgItemTextW(hwnd, IDC_REPL_FROM, value->from.c_str());
            SetDlgItemTextW(hwnd, IDC_REPL_TO, value->to.c_str());
            CheckDlgButton(hwnd, IDC_REPL_WHOLE, value->whole_word ? BST_CHECKED : BST_UNCHECKED);
            update_replacement_ok(hwnd);
            theme::apply(hwnd);
            return TRUE;   // the focus goes to "Instead of"
        }
        if (INT_PTR themed = 0; theme_message(hwnd, message, wparam, lparam, &themed)) return themed;
        theme_broadcast(hwnd, message, lparam);
        if (message != WM_COMMAND) return FALSE;
        switch (LOWORD(wparam)) {
            case IDC_REPL_FROM:
            case IDC_REPL_TO:
                if (HIWORD(wparam) == EN_CHANGE) update_replacement_ok(hwnd);
                return TRUE;
            case IDOK: {
                auto* value = reinterpret_cast<Replacement*>(GetWindowLongPtrW(hwnd, DWLP_USER));
                const std::wstring from = trim(window_text(GetDlgItem(hwnd, IDC_REPL_FROM)));
                const std::wstring to = trim(window_text(GetDlgItem(hwnd, IDC_REPL_TO)));
                if (from.empty() || to.empty()) return TRUE;
                *value = {from, to, IsDlgButtonChecked(hwnd, IDC_REPL_WHOLE) == BST_CHECKED};
                EndDialog(hwnd, IDOK);
                return TRUE;
            }
            case IDCANCEL: EndDialog(hwnd, IDCANCEL); return TRUE;
            default: return FALSE;
        }
    } catch (...) {   // nothing may unwind into the dialog manager
        return FALSE;
    }
}

// IDD_WORDLIST edits the word list at lParam, one word per line.
INT_PTR CALLBACK word_list_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    try {
        if (message == WM_INITDIALOG) {
            SetWindowLongPtrW(hwnd, DWLP_USER, lparam);
            const HWND edit = GetDlgItem(hwnd, IDC_WORDS);
            Edit_LimitText(edit, 0);
            SetWindowTextW(edit, join_lines(*reinterpret_cast<const std::vector<std::wstring>*>(lparam)).c_str());
            SetFocus(edit);
            Edit_SetSel(edit, 0, 0);   // a caret at the top, not the whole list selected (typing would replace it)
            theme::apply(hwnd);
            return FALSE;
        }
        if (INT_PTR themed = 0; theme_message(hwnd, message, wparam, lparam, &themed)) return themed;
        theme_broadcast(hwnd, message, lparam);
        if (message != WM_COMMAND) return FALSE;
        switch (LOWORD(wparam)) {
            case IDC_WORDS_RESTORE: SetDlgItemTextW(hwnd, IDC_WORDS, join_lines(default_censor_words()).c_str()); return TRUE;
            case IDOK:
                *reinterpret_cast<std::vector<std::wstring>*>(GetWindowLongPtrW(hwnd, DWLP_USER)) = split_lines(window_text(GetDlgItem(hwnd, IDC_WORDS)));
                EndDialog(hwnd, IDOK);
                return TRUE;
            case IDCANCEL: EndDialog(hwnd, IDCANCEL); return TRUE;
            default: return FALSE;
        }
    } catch (...) {
        return FALSE;
    }
}
} // namespace

HWND TextPage::create(HINSTANCE instance, HWND parent, const std::wstring& lexicon_path, Events events) {
    instance_ = instance;
    path_ = lexicon_path;
    events_ = std::move(events);
    return CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_PAGE_TEXT), parent, proc, reinterpret_cast<LPARAM>(this));
}

INT_PTR CALLBACK TextPage::proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    try {
        if (message == WM_INITDIALOG) {
            auto* page = reinterpret_cast<TextPage*>(lparam);
            SetWindowLongPtrW(hwnd, DWLP_USER, lparam);
            page->hwnd_ = hwnd;
            page->init_controls();
            return FALSE;   // the main dialog decides where the focus goes (and applies the theme to the page)
        }
        if (INT_PTR themed = 0; theme_message(hwnd, message, wparam, lparam, &themed)) return themed;
        auto* page = reinterpret_cast<TextPage*>(GetWindowLongPtrW(hwnd, DWLP_USER));
        if (!page) return FALSE;
        if (message == WM_COMMAND) return page->on_command(LOWORD(wparam), HIWORD(wparam));
        // A notification the page does not answer is left to DefDlgProc (0), whatever a custom draw left in
        // DWLP_MSGRESULT; the ones it handles answer 0, set after the handler, which may paint (a message box).
        if (message == WM_NOTIFY && page->on_notify(reinterpret_cast<const NMHDR*>(lparam))) {
            SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, 0);
            return TRUE;
        }
    } catch (...) {   // nothing may unwind into the dialog manager
    }
    return FALSE;
}

void TextPage::init_controls() {
    const HWND list = item(IDC_REPL_LIST);
    ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_LABELTIP);
    add_list_column(list, 0, L"Instead of", 150);
    add_list_column(list, 1, L"Say", 200);
    add_list_column(list, 2, L"Whole word", 80);
    const HWND links = item(IDC_LINKS);
    for (const wchar_t* name : kLinkNames) ComboBox_AddString(links, name);
    const HWND bias = item(IDC_BIAS);   // the seven fixed choices, in bias_names() order
    for (const std::wstring& title : bias_titles()) ComboBox_AddString(bias, title.c_str());
    // The check box in front of this box is no static label, so the box gets its name for screen readers here.
    set_accessible_name(item(IDC_CENSOR_WORD), L"Replace swear words with");
    // The long-word limit takes three digits; its spin button takes it as its buddy, which puts the spin at the box's
    // right edge (UDS_ALIGNRIGHT), and keeps to 10..100. Its name for screen readers carries the unit, which the static
    // before it ("longer than:") would leave out and the static after it ("characters") cannot give.
    const HWND limit = item(IDC_LONG_WORD_LIMIT);
    const HWND spin = item(IDC_LONG_WORD_SPIN);
    SendMessageW(spin, UDM_SETBUDDY, reinterpret_cast<WPARAM>(limit), 0);
    SendMessageW(spin, UDM_SETRANGE32, kMinLongWordLimit, kMaxLongWordLimit);
    Edit_LimitText(limit, 3);
    set_accessible_name(limit, L"longer than (characters):");
}

void TextPage::load(std::vector<std::wstring>& problems) {
    TextRules rules;
    std::string error;
    if (!load_lexicon(path_, rules, error))
        problems.push_back(L"The speech text rules could not be read, so the defaults are shown (" + to_utf16(error) + L").");
    rules.censor_replacement = censor_word_or_default(rules.censor_replacement);   // what the engine says for a blank one
    saved_ = rules;
    replacements_ = rules.replacements;
    censor_words_ = rules.censor_words;
    CheckDlgButton(hwnd_, IDC_CENSOR_ENABLE, rules.censor_enabled ? BST_CHECKED : BST_UNCHECKED);
    SetDlgItemTextW(hwnd_, IDC_CENSOR_WORD, rules.censor_replacement.c_str());
    const auto mode = std::find(std::begin(kLinkModes), std::end(kLinkModes), rules.links);
    ComboBox_SetCurSel(item(IDC_LINKS), mode == std::end(kLinkModes) ? 0 : static_cast<int>(mode - std::begin(kLinkModes)));
    const auto bias = std::find(bias_names().begin(), bias_names().end(), rules.bias);   // load_lexicon read it as one of them
    ComboBox_SetCurSel(item(IDC_BIAS), bias == bias_names().end() ? 1 : static_cast<int>(bias - bias_names().begin()));   // else Common
    CheckDlgButton(hwnd_, IDC_NUMBERS, rules.numbers ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd_, IDC_SYMBOLS, rules.symbols ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd_, IDC_SYMBOL_REPEATS, rules.symbol_repeats ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd_, IDC_LETTERS, rules.repeated_letters ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd_, IDC_LONG_WORDS, rules.long_words ? BST_CHECKED : BST_UNCHECKED);
    SetDlgItemInt(hwnd_, IDC_LONG_WORD_LIMIT, rules.long_word_limit, FALSE);
    update_long_word_controls();
    fill_list(replacements_.empty() ? -1 : 0);
}

TextRules TextPage::read() const {
    TextRules r;
    r.replacements = replacements_;
    r.censor_enabled = IsDlgButtonChecked(hwnd_, IDC_CENSOR_ENABLE) == BST_CHECKED;
    r.censor_replacement = censor_word_or_default(window_text(item(IDC_CENSOR_WORD)));
    r.censor_words = censor_words_;
    const int mode = ComboBox_GetCurSel(item(IDC_LINKS));
    r.links = mode >= 0 && mode < static_cast<int>(std::size(kLinkModes)) ? kLinkModes[mode] : LinkMode::Site;
    const int bias = ComboBox_GetCurSel(item(IDC_BIAS));
    r.bias = bias >= 0 && bias < static_cast<int>(bias_names().size()) ? bias_names()[static_cast<size_t>(bias)] : std::wstring(L"common");
    r.numbers = IsDlgButtonChecked(hwnd_, IDC_NUMBERS) == BST_CHECKED;
    r.roman_numerals = saved_.roman_numerals;   // no control (spec 3.4c): what the file says goes back as it was
    r.foreign_scripts = saved_.foreign_scripts;   // no control (spec 3.4e): the same
    r.symbols = IsDlgButtonChecked(hwnd_, IDC_SYMBOLS) == BST_CHECKED;
    r.symbol_repeats = IsDlgButtonChecked(hwnd_, IDC_SYMBOL_REPEATS) == BST_CHECKED;
    r.repeated_letters = IsDlgButtonChecked(hwnd_, IDC_LETTERS) == BST_CHECKED;
    r.long_words = IsDlgButtonChecked(hwnd_, IDC_LONG_WORDS) == BST_CHECKED;
    BOOL ok = FALSE;
    const UINT limit = GetDlgItemInt(hwnd_, IDC_LONG_WORD_LIMIT, &ok, FALSE);
    r.long_word_limit = ok ? std::clamp<unsigned>(limit, kMinLongWordLimit, kMaxLongWordLimit) : saved_.long_word_limit;   // blank or no number: as saved
    return r;
}

bool TextPage::apply(std::wstring& error) {
    show_long_word_limit();   // 500 typed is 100 stored, and the box says so
    const TextRules rules = read();
    if (rules == saved_) return true;
    std::string save_error;
    if (!save_lexicon(path_, rules, save_error)) {
        error = L"The speech text rules could not be saved (" + to_utf16(save_error) + L").";
        return false;
    }
    saved_ = rules;
    return true;
}

void TextPage::add_replacement(const Replacement& replacement) {
    if (trim(replacement.from).empty()) return;
    const auto same = std::find_if(replacements_.begin(), replacements_.end(),
                                   [&](const Replacement& r) { return same_text(r.from, replacement.from); });
    int index = static_cast<int>(replacements_.size());
    if (same != replacements_.end()) {
        index = static_cast<int>(same - replacements_.begin());
        *same = replacement;
    } else {
        replacements_.push_back(replacement);
    }
    fill_list(index);
    events_.changed();
}

INT_PTR TextPage::on_command(int id, int code) {
    switch (id) {
        case IDC_REPL_ADD: add_new(); break;
        case IDC_REPL_EDIT: edit_selected(); break;
        case IDC_REPL_REMOVE: remove_selected(); break;
        case IDC_CENSOR_EDITLIST: edit_word_list(); break;
        case IDC_CENSOR_ENABLE:
        case IDC_NUMBERS:
        case IDC_SYMBOLS:
        case IDC_SYMBOL_REPEATS:
        case IDC_LETTERS:
            if (code == BN_CLICKED) events_.changed();
            break;
        case IDC_LONG_WORDS:
            if (code == BN_CLICKED) {
                update_long_word_controls();
                events_.changed();
            }
            break;
        case IDC_CENSOR_WORD:
            if (code == EN_CHANGE) events_.changed();
            break;
        case IDC_LONG_WORD_LIMIT:   // typed, or stepped by the spin button (which sets the box's text)
            if (code == EN_CHANGE) events_.changed();
            else if (code == EN_KILLFOCUS) show_long_word_limit();   // as the Voice page's pause box
            break;
        case IDC_LINKS:
        case IDC_BIAS:
            if (code == CBN_SELCHANGE) events_.changed();
            break;
        default: return FALSE;
    }
    return TRUE;
}

// TRUE for the notifications handled here (their answer is ignored); any other is not answered.
INT_PTR TextPage::on_notify(const NMHDR* header) {
    if (header->idFrom != IDC_REPL_LIST) return FALSE;
    if (header->code == LVN_ITEMCHANGED) {
        if (reinterpret_cast<const NMLISTVIEW*>(header)->uChanged & LVIF_STATE) update_buttons();
        return TRUE;
    }
    if (header->code == NM_DBLCLK) {
        if (reinterpret_cast<const NMITEMACTIVATE*>(header)->iItem >= 0) edit_selected();
        return TRUE;
    }
    return FALSE;
}

void TextPage::fill_list(int select) {
    const HWND list = item(IDC_REPL_LIST);
    ListView_DeleteAllItems(list);
    for (size_t i = 0; i < replacements_.size(); ++i) {
        const Replacement& r = replacements_[i];
        LVITEMW row{};
        row.mask = LVIF_TEXT;
        row.iItem = static_cast<int>(i);
        row.pszText = const_cast<LPWSTR>(r.from.c_str());
        const int index = ListView_InsertItem(list, &row);
        ListView_SetItemText(list, index, 1, const_cast<LPWSTR>(r.to.c_str()));
        ListView_SetItemText(list, index, 2, const_cast<LPWSTR>(r.whole_word ? L"Yes" : L"No"));
    }
    if (select >= 0 && select < static_cast<int>(replacements_.size())) {
        ListView_SetItemState(list, select, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(list, select, FALSE);
    }
    update_buttons();
}

int TextPage::selected_index() const {
    const int row = ListView_GetNextItem(item(IDC_REPL_LIST), -1, LVNI_SELECTED);
    return row >= 0 && static_cast<size_t>(row) < replacements_.size() ? row : -1;
}

bool TextPage::edit_dialog(Replacement& value) {
    return DialogBoxParamW(instance_, MAKEINTRESOURCEW(IDD_REPLACEMENT), GetAncestor(hwnd_, GA_ROOT), replacement_proc,
                           reinterpret_cast<LPARAM>(&value)) == IDOK;
}

void TextPage::add_new() {
    Replacement value;
    if (edit_dialog(value)) add_replacement(value);
}

void TextPage::edit_selected() {
    int selected = selected_index();
    if (selected < 0) return;
    Replacement value = replacements_[static_cast<size_t>(selected)];
    if (!edit_dialog(value)) return;
    replacements_[static_cast<size_t>(selected)] = value;
    for (size_t i = 0; i < replacements_.size(); ++i) {   // another rule for the same text could never apply now
        if (static_cast<int>(i) == selected || !same_text(replacements_[i].from, value.from)) continue;
        replacements_.erase(replacements_.begin() + static_cast<std::ptrdiff_t>(i));
        if (static_cast<int>(i) < selected) --selected;
        break;
    }
    fill_list(selected);
    events_.changed();
}

void TextPage::remove_selected() {
    const int selected = selected_index();
    if (selected < 0) return;
    replacements_.erase(replacements_.begin() + selected);
    fill_list(std::min(selected, static_cast<int>(replacements_.size()) - 1));
    events_.changed();
}

// The editor shows the list in use (the default one while censor_words_ is empty). An emptied list cannot be stored
// (the file's empty list means the default one), so it turns the filter off instead.
void TextPage::edit_word_list() {
    std::vector<std::wstring> words = censor_words_.empty() ? default_censor_words() : censor_words_;
    if (DialogBoxParamW(instance_, MAKEINTRESOURCEW(IDD_WORDLIST), GetAncestor(hwnd_, GA_ROOT), word_list_proc,
                        reinterpret_cast<LPARAM>(&words)) != IDOK)
        return;
    if (words.empty()) {
        censor_words_.clear();
        CheckDlgButton(hwnd_, IDC_CENSOR_ENABLE, BST_UNCHECKED);
        events_.status(L"The swear word list was empty, so the swear filter is now off (the default list is kept).");
    } else {
        censor_words_ = same_words(words, default_censor_words()) ? std::vector<std::wstring>{} : words;
    }
    events_.changed();
}

void TextPage::update_buttons() {
    const bool selected = selected_index() >= 0;
    enable_control(item(IDC_REPL_EDIT), selected);
    enable_control(item(IDC_REPL_REMOVE), selected);
}

// As the Voice page's Advanced sliders: the limit and what goes with it are enabled only while Skip long words is
// ticked, the labels too, so their access key (Alt+H) leads nowhere while the box is off.
void TextPage::update_long_word_controls() {
    const bool on = IsDlgButtonChecked(hwnd_, IDC_LONG_WORDS) == BST_CHECKED;
    for (const int id : {IDC_LONG_WORD_LABEL, IDC_LONG_WORD_LIMIT, IDC_LONG_WORD_SPIN, IDC_LONG_WORD_UNIT}) enable_control(item(id), on);
}

void TextPage::show_long_word_limit() {
    BOOL ok = FALSE;
    const UINT shown = GetDlgItemInt(hwnd_, IDC_LONG_WORD_LIMIT, &ok, FALSE);
    const unsigned limit = read().long_word_limit;
    if (!ok || shown != limit) SetDlgItemInt(hwnd_, IDC_LONG_WORD_LIMIT, limit, FALSE);
}

} // namespace kokoro_sapi::settings
