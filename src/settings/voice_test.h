#pragma once
#include <windows.h>
#include <mmsystem.h>
#include <atomic>
#include <cstddef>
#include <mutex>
#include <string>
#include <thread>
#include "host_client.h"

namespace kokoro_sapi::settings {

// Test voice (spec 3.3b): one sentence spoken with one voice of the catalogue straight through the host, played on
// the default output device as it arrives. The UI thread calls start(), stop() and finish(); the work runs on a thread
// of its own, which posts `done_message` (wParam: the test's generation) to `notify` as its last act; the UI thread
// then calls finish(). A done_message whose wParam is not generation() belongs to an earlier, stopped test: ignore it.
struct VoiceTestRequest {
    HostLocation where;            // host exe, model folder, espeak data (pipe_override / idle_seconds: self-test)
    std::string voice_id;          // UTF-8 catalogue id, sent with every SYNTH
    std::wstring text;             // spoken as typed, split into sentences with split_sentences()
    std::string language;          // the voice's BCP-47 tag, for split_sentences ("Sr." in Spanish and Portuguese)
    float speed = 1.0f;            // kokoro_speed(speed setting, 0)
    float gain = 1.0f;             // volume boost / 100, applied with apply_gain_limited (the engine's limiter)
    int sentence_pause_ms = 200;   // silence between sentences
    bool play = true;              // false: the audio is counted, not played (the self-test's machine may have no sound device)
};

class VoiceTester {
public:
    // Finished: every sentence played to the end. Stopped: stop() or the window closing. StartFailed: the host could
    // not be connected to (error: HostClient's message, or "the voice host did not answer within 30 s"). PlayFailed:
    // the output device could not be opened or written (error: waveOutGetErrorTextW's text). Failed: the host was
    // lost, did not finish a sentence within 90 s (the engine's kPieceTimeoutMs) or answered DONE with an error (error:
    // "the voice host could not synthesize the sentence", followed by ": <message>" of the host's last Error frame for
    // that request when it sent one).
    enum class Outcome { Finished, Stopped, StartFailed, PlayFailed, Failed };
    struct Result { Outcome outcome = Outcome::Failed; std::wstring error; size_t samples = 0; };
    VoiceTester() = default;
    VoiceTester(const VoiceTester&) = delete;
    VoiceTester& operator=(const VoiceTester&) = delete;
    ~VoiceTester();   // stop()
    // Starts a test, ending one that still runs. False (nothing posted) when the thread cannot be started.
    bool start(const VoiceTestRequest& request, HWND notify, UINT done_message);
    // Ends the test at once: playback reset, the request in flight cancelled, the pipe closed; joins the thread.
    void stop();
    bool running() const { return running_; }
    unsigned generation() const { return generation_; }   // of the test started last
    Result finish();   // on done_message: joins the thread and gives the outcome; running() is false afterwards

private:
    Result run(const VoiceTestRequest& request);   // on the worker thread

    std::thread thread_;
    std::atomic<bool> abort_{false};
    std::mutex wave_mutex_;          // guards wave_: the worker opens, writes and closes it, stop() resets it
    HWAVEOUT wave_ = nullptr;
    bool running_ = false;           // UI thread: started and not finished or stopped yet
    unsigned generation_ = 0;        // UI thread
    Result result_;                  // written by the worker before it posts done_message, read after the join
};

} // namespace kokoro_sapi::settings
