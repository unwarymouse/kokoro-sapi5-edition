#pragma once
#include <string>
struct ISpVoice;
namespace kokoro_sapi::settings {
// Speaks through SAPI with the Kokoro TTS token, so the test exercises the installed engine, the host and
// the settings just written. One instance per dialog; create on the UI thread (STA).
class SpeakTester {
public:
    ~SpeakTester();
    bool speak(const std::wstring& text, std::wstring& error);   // async; error when the token is missing
    void stop();
    bool speaking() const;
private:
    ISpVoice* voice_ = nullptr;
    bool ensure_voice(std::wstring& error);
};
}
