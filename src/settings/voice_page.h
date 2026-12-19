#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include <vector>
#include "added_voices.h"
#include "settings.h"
#include "voice_test.h"
#include "voices_model.h"

namespace kokoro_sapi::settings {

struct DialogContext;

// The Voice tab (spec 3.3 items 1-4, the volume boost and 3.3b's buttons): the voices of the catalogue
// (<model>\voices.json), speed, volume boost and sentence pause, and Test voice, Add voice, Remove voice and Refresh. A child dialog
// (IDD_PAGE_VOICE) of the main dialog; it stores the user's settings at ctx.settings_key when apply() runs.
class VoicePage {
public:
    struct Events {
        std::function<void()> changed;                     // a control changed: the main dialog recomputes Apply
        std::function<void(const std::wstring&)> status;   // a line for the status bar
        std::function<std::wstring()> test_sentence;   // Test voice pressed: the main dialog ends a Speak still running and gives the Test group's sentence
        // A voice was selected: the sample sentence in its language, which the main dialog shows unless the user typed their own
        std::function<void(const std::wstring&)> offer_sample;
    };
    // `ctx` must outlive the page.
    HWND create(HINSTANCE instance, HWND parent, const DialogContext& ctx, Events events);
    HWND hwnd() const { return hwnd_; }
    // Reads the voice catalogue and the stored settings into the controls; problems are appended to `problems`.
    void load(std::vector<std::wstring>& problems);
    // What keeps the active voice from starting, judged by the catalogue as last read: empty when the catalogue lists
    // it. The window's voice check starts a host only then.
    std::wstring files_problem() const;
    UserSettings read() const;                // the settings as the controls show them
    bool changed() const { return !(read() == saved_); }
    bool apply(std::wstring& error);          // writes the settings when they differ from the stored ones
    const std::wstring& active_id() const { return active_id_; }
    std::wstring active_name() const;         // the active voice's display name; its id when it is not in the catalogue
    void stop_test();                         // ends a running Test voice: "Test stopped." (Stop, Speak)
    size_t last_test_samples() const { return last_test_samples_; }   // of the last test that ended (the self-test)
    const std::vector<ListedVoice>& voices() const { return voices_; }   // in list order (the self-test)
    void sort_by(VoiceColumn column);   // a click on the column's heading: by it, the other way round when it already is
    bool test_running() const { return tester_.running(); }   // a Test voice started and not ended yet (the self-test)

private:
    static INT_PTR CALLBACK proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    void init_controls();
    INT_PTR on_command(int id, int code);
    INT_PTR on_notify(const NMHDR* header);
    void on_scroll(HWND control);
    void fill_list(const std::wstring& select_id);
    void reload_catalogue(std::vector<std::wstring>& problems);   // reads voices.json again into catalogue_ and voices_
    void mark_active();
    void show_sort_arrow();
    void show_speed();
    void show_boost();
    void update_buttons();
    void use_selected();
    void test_selected();
    void add_voice();
    void remove_selected();
    void on_job_done();
    void refresh();
    void on_test_done(WPARAM generation);
    int selected_index() const;
    const ListedVoice* find(const std::wstring& id) const;
    std::wstring list_name(const ListedVoice& voice) const;
    HWND item(int id) const { return GetDlgItem(hwnd_, id); }

    const DialogContext* ctx_ = nullptr;
    Events events_;
    HWND hwnd_ = nullptr;
    VoiceCatalogue catalogue_;              // as last read
    std::vector<ListedVoice> voices_;       // in list order: row i shows voices_[i]
    UserSettings saved_;                    // as stored, ActiveVoice resolved to the voice it stands for
    std::wstring active_id_;                // the voice the settings will name
    VoiceTester tester_;                    // Test voice
    VoiceJob job_;                          // Add voice or Remove voice
    std::wstring testing_name_;             // the display name of the voice the test speaks with
    size_t last_test_samples_ = 0;
    VoiceColumn sort_column_ = VoiceColumn::language;   // the list's order
    bool sort_ascending_ = true;
    int offered_row_ = -1;                  // the row whose sample sentence was last offered
};

} // namespace kokoro_sapi::settings
