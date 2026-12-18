#include "engine.h"
#include <cstdint>
#include <memory>
#include <utility>
#include "paths.h"

namespace kokoro_sapi::engine {

std::atomic<long> g_object_count{0};
HMODULE g_module = nullptr;

namespace {
struct CoTaskMemFreer { void operator()(void* p) const noexcept { CoTaskMemFree(p); } };

// The token's string value `name`; empty when there is no token or the value is missing.
std::wstring token_string(ISpObjectToken* token, const wchar_t* name) {
    if (!token) return {};
    LPWSTR raw = nullptr;
    const HRESULT hr = token->GetStringValue(name, &raw);
    const std::unique_ptr<wchar_t, CoTaskMemFreer> owned(raw);
    return SUCCEEDED(hr) && raw ? std::wstring(raw) : std::wstring();
}

constexpr DWORD kCppExceptionCode = 0xE06D7363;   // the SEH code MSVC's `throw` raises

enum class WaitEnd { ProcessExited, Quit, WindowProcThrew };

// run_settings_ui's modal part: disables `parent` (when it is an enabled window) and dispatches this thread's
// messages until the settings process exits. A WM_QUIT ends the wait undispatched (Quit, its exit code in
// *quit_code). On every way out the parent is enabled again and both process handles are closed.
// A C++ exception that a window procedure throws through DispatchMessageW stops here (WindowProcThrew). It must not
// reach a C++ frame of ours: under /EHsc the compiler takes DispatchMessageW (extern "C") as never throwing, and a
// scratch test of that (MSVC 14.51) skipped the destructors on x64 and crashed or corrupted the heap on x86. So this is
// SEH, an __except for C++ exceptions and a __finally for the cleanup, with no C++ objects in the function (C2712).
WaitEnd wait_for_settings(const PROCESS_INFORMATION& pi, HWND parent, WPARAM* quit_code) {
    const bool disable = parent && IsWindow(parent) && IsWindowEnabled(parent);
    WaitEnd end = WaitEnd::ProcessExited;
    __try {
        __try {
            if (disable) EnableWindow(parent, FALSE);
            bool quit = false;
            while (!quit) {
                // MWMO_INPUTAVAILABLE: also wake for messages that were already in the queue before the wait.
                const DWORD r = MsgWaitForMultipleObjectsEx(1, &pi.hProcess, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                if (r != WAIT_OBJECT_0 + 1) break;   // the process exited (WAIT_OBJECT_0) or the wait failed
                MSG msg;
                while (!quit && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    if (msg.message == WM_QUIT) { quit = true; *quit_code = msg.wParam; }
                    else { TranslateMessage(&msg); DispatchMessageW(&msg); }
                }
            }
            if (quit) end = WaitEnd::Quit;
        } __except (GetExceptionCode() == kCppExceptionCode ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
            end = WaitEnd::WindowProcThrew;
        }
    } __finally {
        if (disable) { EnableWindow(parent, TRUE); SetForegroundWindow(parent); }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return end;
}
} // namespace

std::wstring dll_directory() { return module_directory(g_module); }

TokenPaths read_token_paths(ISpObjectToken* token) {
    TokenPaths out;
    out.install_dir = token_string(token, L"InstallDir");
    out.default_voice = token_string(token, L"DefaultVoice");
    if (out.install_dir.empty()) out.install_dir = parent_directory(parent_directory(dll_directory()));
    out.model_dir = model_dir_of(out.install_dir);
    if (out.default_voice.empty()) out.default_voice = kDefaultVoiceId;
    return out;
}

CKokoroEngine::CKokoroEngine() { ++g_object_count; }   // nothing else: SAPI also creates instances just for the UI calls

CKokoroEngine::~CKokoroEngine() {
    if (token_) token_->Release();
    --g_object_count;
}

STDMETHODIMP CKokoroEngine::QueryInterface(REFIID riid, void** ppv) {
    try {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ISpTTSEngine)) *ppv = static_cast<ISpTTSEngine*>(this);
        else if (riid == __uuidof(ISpObjectWithToken)) *ppv = static_cast<ISpObjectWithToken*>(this);
        else if (riid == __uuidof(ISpTokenUI)) *ppv = static_cast<ISpTokenUI*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    } catch (...) { return E_FAIL; }
}

STDMETHODIMP_(ULONG) CKokoroEngine::AddRef() { return static_cast<ULONG>(++ref_); }

STDMETHODIMP_(ULONG) CKokoroEngine::Release() {
    const long left = --ref_;
    if (left == 0) delete this;
    return static_cast<ULONG>(left);
}

// Runs on the client's thread inside its SetVoice: three registry values through the token, no file I/O, no host.
STDMETHODIMP CKokoroEngine::SetObjectToken(ISpObjectToken* token) {
    try {
        if (!token) return E_INVALIDARG;
        TokenPaths read = read_token_paths(token);   // before taking the lock, so a throw leaves the state untouched
        ISpObjectToken* old = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            token->AddRef();
            old = token_;
            token_ = token;
            paths_ = std::move(read);
        }
        if (old) old->Release();
        return S_OK;
    } catch (...) { return E_FAIL; }
}

STDMETHODIMP CKokoroEngine::GetObjectToken(ISpObjectToken** token) {
    try {
        if (!token) return E_POINTER;
        *token = nullptr;
        std::lock_guard<std::mutex> lock(mutex_);
        *token = token_;
        if (!token_) return S_FALSE;
        token_->AddRef();
        return S_OK;
    } catch (...) { return E_FAIL; }
}

TokenPaths CKokoroEngine::paths() {
    std::lock_guard<std::mutex> lock(mutex_);
    return paths_;
}

// Always 16-bit mono PCM at 24000 Hz, Kokoro's own rate; SAPI converts to the device format. Touches no state (it can run while Speak does).
STDMETHODIMP CKokoroEngine::GetOutputFormat(const GUID*, const WAVEFORMATEX*, GUID* out_id, WAVEFORMATEX** out_wfx) {
    try {
        if (!out_id || !out_wfx) return E_POINTER;
        *out_wfx = nullptr;
        *out_id = SPDFID_WaveFormatEx;
        auto* w = static_cast<WAVEFORMATEX*>(CoTaskMemAlloc(sizeof(WAVEFORMATEX)));
        if (!w) return E_OUTOFMEMORY;
        w->wFormatTag = WAVE_FORMAT_PCM; w->nChannels = 1; w->nSamplesPerSec = 24000; w->wBitsPerSample = 16;
        w->nBlockAlign = 2; w->nAvgBytesPerSec = 48000; w->cbSize = 0;
        *out_wfx = w;
        return S_OK;
    } catch (...) { return E_FAIL; }
}

STDMETHODIMP CKokoroEngine::IsUISupported(LPCWSTR type, void*, ULONG, IUnknown*, BOOL* supported) {
    try {
        if (!supported) return E_POINTER;
        *supported = (type && wcscmp(type, SPDUI_EngineProperties) == 0) ? TRUE : FALSE;
        return S_OK;
    } catch (...) { return E_FAIL; }
}

// SAPI calls this on a fresh instance without SetObjectToken, so everything comes from `token` (which may be NULL).
STDMETHODIMP CKokoroEngine::DisplayUI(HWND parent, LPCWSTR, LPCWSTR type, void*, ULONG, ISpObjectToken* token, IUnknown*) {
    try {
        if (!type || wcscmp(type, SPDUI_EngineProperties) != 0) return E_INVALIDARG;
        const TokenPaths p = read_token_paths(token);
        return run_settings_ui(parent, p.install_dir);
    } catch (...) { return E_FAIL; }
}

// Starts <install>\bin\KokoroVoiceSettings.exe --parent <hwnd> and blocks, pumping messages, until it exits.
// The parent window is disabled meanwhile, as a modal dialog would do. S_OK also when the window was cancelled.
// A WM_QUIT that arrives meanwhile ends the wait (the settings window stays open) and is posted again on the way
// out, so the host's own message loop still sees it. E_FAIL if one of the host's window procedures threw meanwhile.
HRESULT run_settings_ui(HWND parent, const std::wstring& install_dir) {
    try {
        const std::wstring exe = join_path(join_path(install_dir, L"bin"), L"KokoroVoiceSettings.exe");
        if (!file_exists(exe)) { MessageBoxW(parent, L"Kokoro TTS Voice Settings was not found. Please reinstall Kokoro TTS.", L"Kokoro TTS", MB_OK | MB_ICONERROR); return S_OK; }
        std::wstring cmd = L"\"" + exe + L"\" --parent " + std::to_wstring(reinterpret_cast<uintptr_t>(parent));
        STARTUPINFOW si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            MessageBoxW(parent, L"Kokoro TTS Voice Settings could not be started.", L"Kokoro TTS", MB_OK | MB_ICONERROR); return S_OK;
        }
        AllowSetForegroundWindow(pi.dwProcessId);
        WPARAM quit_code = 0;
        switch (wait_for_settings(pi, parent, &quit_code)) {
            case WaitEnd::Quit: PostQuitMessage(static_cast<int>(quit_code)); return S_OK;
            case WaitEnd::WindowProcThrew: return E_FAIL;
            default: return S_OK;
        }
    } catch (...) { return E_FAIL; }
}

} // namespace kokoro_sapi::engine
