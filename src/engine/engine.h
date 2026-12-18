#pragma once
#include <windows.h>
#include <sapi.h>
#include <sapiddk.h>
#include <atomic>
#include <mutex>
#include <string>
#include "bias.h"
#include "host_client.h"
#include "lexicon.h"
#include "settings.h"
#include "voice_catalogue.h"

namespace kokoro_sapi::engine {

extern std::atomic<long> g_object_count;       // live engine objects + class factories, for DllCanUnloadNow
extern HMODULE g_module;                        // set in DllMain

struct TokenPaths { std::wstring install_dir, model_dir, default_voice; };
// InstallDir / DefaultVoice from the token (NULL allowed). Each value the token lacks (or holds empty) falls back on its
// own: the DLL's grandparent folder (bin\x64\KokoroSapi.dll -> install dir) and kDefaultVoiceId. model_dir is always
// model_dir_of(install_dir).
TokenPaths read_token_paths(ISpObjectToken* token);
std::wstring dll_directory();

class CKokoroEngine final : public ISpTTSEngine, public ISpObjectWithToken, public ISpTokenUI {
public:
    CKokoroEngine();
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;
    STDMETHODIMP SetObjectToken(ISpObjectToken* token) override;
    STDMETHODIMP GetObjectToken(ISpObjectToken** token) override;
    STDMETHODIMP Speak(DWORD flags, REFGUID format_id, const WAVEFORMATEX* wfx, const SPVTEXTFRAG* frags, ISpTTSEngineSite* site) override;
    STDMETHODIMP GetOutputFormat(const GUID* target_id, const WAVEFORMATEX* target_wfx, GUID* out_id, WAVEFORMATEX** out_wfx) override;
    STDMETHODIMP IsUISupported(LPCWSTR type, void* extra, ULONG extra_size, IUnknown* obj, BOOL* supported) override;
    STDMETHODIMP DisplayUI(HWND parent, LPCWSTR title, LPCWSTR type, void* extra, ULONG extra_size, ISpObjectToken* token, IUnknown* obj) override;

    // Used by Speak. paths() copies under mutex_; client_, catalogue_, lexicon_ and bias_ are Speak's alone.
    TokenPaths paths();
    HostClient& client() { return client_; }
    VoiceCatalogueCache& catalogue() { return catalogue_; }
    LexiconCache& lexicon() { return lexicon_; }
    BiasCache& bias() { return bias_; }
private:
    ~CKokoroEngine();
    std::atomic<long> ref_{1};
    std::mutex mutex_;
    ISpObjectToken* token_ = nullptr;
    TokenPaths paths_;
    HostClient client_;              // only Speak touches it (SAPI serializes Speak per instance); every voice uses it
    VoiceCatalogueCache catalogue_;  // <model>\voices.json, re-read when it changes; Speak's alone
    LexiconCache lexicon_;           // the speech text rules (spec 3.4a), re-read when the file changes; Speak's alone
    BiasCache bias_;                 // the normalization bias the rules name (<install>\bias, Common under the field), the same way
};

HRESULT run_settings_ui(HWND parent, const std::wstring& install_dir);

} // namespace kokoro_sapi::engine
