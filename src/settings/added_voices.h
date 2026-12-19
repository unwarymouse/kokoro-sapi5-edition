#pragma once
#include <windows.h>
#include <atomic>
#include <string>
#include <thread>

namespace kokoro_sapi::settings {

// Adding and removing voices (voice_catalogue.h: <install>\voices\<id>\ with <id>.onnx and <id>.bin). A voice comes as the
// zip Kokoro Voice Trainer makes. It is unpacked to a temporary folder and tried there by the voice host, all as the
// user; only then does this program run itself elevated (--install-voice, --remove-voice) to copy the checked files into
// the voices folder, which lies under Program Files.

// The id of the one voice in the zip: an <id>.onnx with an <id>.bin beside it, in any folder of the zip. Empty, with an
// `error` sentence, when there is none, more than one, or an id no added voice can have.
std::wstring voice_in_zip(const std::wstring& zip_path, std::wstring& error);
// Unpacks that voice's files into the new folder <staging>\<id>: the .onnx, the .bin and the .MODEL_CARD if there is one.
// `cancel` ends it early. False with an `error` sentence (empty when cancelled).
bool unpack_voice(const std::wstring& zip_path, const std::wstring& id, const std::wstring& staging, const std::atomic<bool>& cancel,
                  std::wstring& error);

// What the elevated process does; Windows error codes, 0 for done. install_voice copies <staged folder>, named by the
// voice's id, to <voices_dir>\<id>, in place of a voice of that id: the old one stays until the new one is complete.
DWORD install_voice(const std::wstring& staged_folder, const std::wstring& voices_dir);
DWORD remove_voice(const std::wstring& id, const std::wstring& voices_dir);
// This program's <install>\voices, from its own place in <install>\bin: what the elevated process works on.
std::wstring own_voices_dir();

// One add or remove at a time, on a thread of its own, which posts `done_message` to `notify` as its last act; the UI
// thread then calls finish().
class VoiceJob {
public:
    struct Result {
        bool ok = false;
        std::wstring error;   // a sentence; empty when the user said no to Windows' question
    };
    ~VoiceJob() { stop(); }
    bool add(const std::wstring& zip_path, const std::wstring& id, const std::wstring& host_exe, HWND notify, UINT done_message);
    bool remove(const std::wstring& id, HWND notify, UINT done_message);
    bool running() const { return thread_.joinable(); }
    bool adding() const { return adding_; }
    const std::wstring& id() const { return id_; }
    Result finish();
    void stop();   // the window is closing: ends what can be ended and waits for the rest
private:
    template <typename Work> bool start(Work work, HWND notify, UINT done_message);
    Result run_add(const std::wstring& zip_path, const std::wstring& host_exe, HWND owner);
    Result run_elevated(const std::wstring& arguments, HWND owner, const wchar_t* failed);
    std::thread thread_;
    std::atomic<bool> cancel_{false};
    bool adding_ = false;
    std::wstring id_;
    Result result_;   // written by the thread before it posts done_message, read after the join
};

} // namespace kokoro_sapi::settings
