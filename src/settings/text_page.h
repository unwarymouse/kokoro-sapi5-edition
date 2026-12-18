#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include <vector>
#include "text_rules.h"

namespace kokoro_sapi::settings {

// The Speech text tab (spec 3.4a): replacements, the swear filter, web links, the normalization bias, numbers, symbol
// runs, repeated letters and long words, stored in the lexicon file. A child dialog (IDD_PAGE_TEXT) of the main dialog;
// it also runs the Replacement and Swear words dialogs.
class TextPage {
public:
    struct Events {
        std::function<void()> changed;                     // a control changed: the main dialog recomputes Apply
        std::function<void(const std::wstring&)> status;   // a line for the status bar
    };
    HWND create(HINSTANCE instance, HWND parent, const std::wstring& lexicon_path, Events events);
    HWND hwnd() const { return hwnd_; }
    // Reads the lexicon file into the controls: the defaults when it is missing; a malformed file adds its error to
    // `problems` and the page starts from the defaults (the file stays as it is until a change is applied).
    void load(std::vector<std::wstring>& problems);
    // The rules as the controls show them; the long-word limit clamped to 10..100 (blank or no number: as saved).
    TextRules read() const;
    bool changed() const { return !(read() == saved_); }
    // The limit box shows what read() gives (500 typed: 100); then save_lexicon when the rules differ from the file's.
    bool apply(std::wstring& error);
    // What the Add dialog does with its result: the rule goes to the end of the list, or replaces the rule for the same
    // text (compared without case), which could never apply after it. A rule without text is ignored.
    void add_replacement(const Replacement& replacement);

private:
    static INT_PTR CALLBACK proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    void init_controls();
    INT_PTR on_command(int id, int code);
    INT_PTR on_notify(const NMHDR* header);
    void fill_list(int select);
    int selected_index() const;
    bool edit_dialog(Replacement& value);
    void add_new();
    void edit_selected();
    void remove_selected();
    void edit_word_list();
    void update_buttons();
    void update_long_word_controls();   // the limit, its spin and its labels follow the Skip long words box
    void show_long_word_limit();        // the limit box shows what read() gives (blank or out-of-range text becomes it)
    HWND item(int id) const { return GetDlgItem(hwnd_, id); }

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    std::wstring path_;
    Events events_;
    TextRules saved_;                          // what the file holds
    std::vector<Replacement> replacements_;    // the list as shown
    std::vector<std::wstring> censor_words_;   // empty = the default list
};

} // namespace kokoro_sapi::settings
