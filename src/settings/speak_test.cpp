// The Test group's voice (spec 3.3 item 5): SAPI's SpVoice with the Kokoro TTS token.
#include "speak_test.h"
#include <windows.h>
#include <sapi.h>
#include <cwchar>
#include <iterator>
#include <utility>

namespace kokoro_sapi::settings {

namespace {
template <class T> void release(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

std::wstring hresult_text(HRESULT hr) {
    wchar_t text[16];
    std::swprintf(text, std::size(text), L"0x%08lX", static_cast<unsigned long>(hr));
    return text;
}
} // namespace

SpeakTester::~SpeakTester() {
    if (!voice_) return;
    voice_->Speak(nullptr, SPF_PURGEBEFORESPEAK, nullptr);   // a test still speaking ends with the window
    release(voice_);
}

// The Kokoro TTS token as sphelper.h's SpEnumTokens(SPCAT_VOICES, L"Name=Kokoro TTS", ...) finds it, without ATL.
bool SpeakTester::ensure_voice(std::wstring& error) {
    if (voice_) return true;
    ISpObjectTokenCategory* category = nullptr;
    IEnumSpObjectTokens* tokens = nullptr;
    ISpObjectToken* token = nullptr;
    ISpVoice* voice = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&category));
    if (SUCCEEDED(hr)) hr = category->SetId(SPCAT_VOICES, FALSE);
    if (SUCCEEDED(hr)) hr = category->EnumTokens(L"Name=Kokoro TTS", nullptr, &tokens);
    if (SUCCEEDED(hr)) hr = tokens->Next(1, &token, nullptr);   // S_FALSE: no such voice
    if (hr != S_OK || !token) {
        error = L"Kokoro TTS is not registered as a Windows voice. Run the installer again.";
    } else {
        hr = CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&voice));
        if (SUCCEEDED(hr)) hr = voice->SetVoice(token);
        if (SUCCEEDED(hr)) std::swap(voice_, voice);
        else error = L"The Kokoro TTS voice could not be started (error " + hresult_text(hr) + L").";
    }
    release(voice);
    release(token);
    release(tokens);
    release(category);
    return voice_ != nullptr;
}

bool SpeakTester::speak(const std::wstring& text, std::wstring& error) {
    if (!ensure_voice(error)) return false;
    const HRESULT hr = voice_->Speak(text.c_str(), SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
    if (SUCCEEDED(hr)) return true;
    error = L"Kokoro TTS could not speak the test sentence (error " + hresult_text(hr) + L").";
    return false;
}

void SpeakTester::stop() {
    if (voice_) voice_->Speak(nullptr, SPF_PURGEBEFORESPEAK, nullptr);
}

bool SpeakTester::speaking() const {
    if (!voice_) return false;
    SPVOICESTATUS status{};
    return SUCCEEDED(voice_->GetStatus(&status, nullptr)) && status.dwRunningState == SPRS_IS_SPEAKING;
}

} // namespace kokoro_sapi::settings
