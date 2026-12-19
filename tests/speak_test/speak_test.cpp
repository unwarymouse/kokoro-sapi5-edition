// The engine's Speak, the real src/engine/speak.cpp, between a SAPI site and a voice host that are both fakes of this
// file: what it asks the host to say in which language, its events, skip, abort and a lost host, without SAPI, a
// registered voice, the pipe or the model. The build renames load_user_settings and log_dir for both files, so neither the user's
// settings nor their log are touched.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include "engine.h"
#include <deque>
#include <string>
#include <vector>
#include "paths.h"

using namespace kokoro_sapi;
using namespace kokoro_sapi::engine;

namespace {
UserSettings g_settings;
std::vector<proto::SynthRequest> g_sent;
std::deque<proto::Frame> g_frames;
int g_connects = 0;
int g_lose_at = 0;      // the host goes away on this request (1-based; 0: never)
bool g_lost = false;
bool g_silent = false;  // the host never answers
constexpr size_t kPieceSamples = 24000;
} // namespace

namespace kokoro_sapi {
UserSettings fake_user_settings(const wchar_t*, HKEY) { return g_settings; }
std::wstring fake_log_dir() {
    wchar_t temp[MAX_PATH + 1]{};
    GetTempPathW(MAX_PATH + 1, temp);
    return join_path(temp, L"kokoro_sapi_tests");
}

HostClient::ConnectResult HostClient::connect(const HostLocation&, DWORD, const std::function<bool()>&, std::wstring&) {
    close();
    ++g_connects;
    pipe_ = PipeStream(CreateEventW(nullptr, TRUE, FALSE, nullptr));   // any handle: connected() asks for one
    g_lost = false;
    return ConnectResult::Ok;
}
bool HostClient::send_synth(const proto::SynthRequest& r) {
    if (g_lost) return false;
    g_sent.push_back(r);
    if (static_cast<int>(g_sent.size()) == g_lose_at) { g_lost = true; return true; }
    if (g_silent) return true;
    proto::AudioFrame audio;
    audio.request_id = r.request_id;
    audio.pcm.assign(kPieceSamples, 1000);
    g_frames.push_back({proto::MsgType::Audio, proto::encode_audio(audio)});
    g_frames.push_back({proto::MsgType::Done, proto::encode_done({r.request_id, proto::kDoneOk})});
    return true;
}
bool HostClient::send_cancel(uint32_t id) {
    if (g_silent) g_frames.push_back({proto::MsgType::Done, proto::encode_done({id, proto::kDoneCancelled})});
    return !g_lost;
}
PipeStream::ReadStatus HostClient::read(proto::Frame& out, DWORD, const std::function<bool()>& should_abort) {
    if (g_frames.empty()) {
        if (g_lost) return PipeStream::ReadStatus::Closed;
        if (should_abort && should_abort()) return PipeStream::ReadStatus::Aborted;
        Sleep(1);
        return PipeStream::ReadStatus::Timeout;
    }
    out = g_frames.front();
    g_frames.pop_front();
    return PipeStream::ReadStatus::Ok;
}
void HostClient::close() { pipe_.close(); g_frames.clear(); }
} // namespace kokoro_sapi

namespace kokoro_sapi::engine {
std::atomic<long> g_object_count{0};
HMODULE g_module = nullptr;
// Any folder that is named: the catalogue is data\voices.json, and there is no lexicon and no host exe to find.
CKokoroEngine::CKokoroEngine() : lexicon_(TEST_REPO_ROOT L"\\no such lexicon.json") { paths_ = {TEST_REPO_ROOT, TEST_REPO_ROOT L"\\data", L"af_heart"}; }
CKokoroEngine::~CKokoroEngine() = default;
TokenPaths CKokoroEngine::paths() { return paths_; }
STDMETHODIMP CKokoroEngine::QueryInterface(REFIID, void**) { return E_NOINTERFACE; }
STDMETHODIMP_(ULONG) CKokoroEngine::AddRef() { return 1; }
STDMETHODIMP_(ULONG) CKokoroEngine::Release() { delete this; return 0; }   // the test's is the only reference
STDMETHODIMP CKokoroEngine::SetObjectToken(ISpObjectToken*) { return E_NOTIMPL; }
STDMETHODIMP CKokoroEngine::GetObjectToken(ISpObjectToken**) { return E_NOTIMPL; }
STDMETHODIMP CKokoroEngine::GetOutputFormat(const GUID*, const WAVEFORMATEX*, GUID*, WAVEFORMATEX**) { return E_NOTIMPL; }
STDMETHODIMP CKokoroEngine::IsUISupported(LPCWSTR, void*, ULONG, IUnknown*, BOOL*) { return E_NOTIMPL; }
STDMETHODIMP CKokoroEngine::DisplayUI(HWND, LPCWSTR, LPCWSTR, void*, ULONG, ISpObjectToken*, IUnknown*) { return E_NOTIMPL; }
} // namespace kokoro_sapi::engine

namespace {
struct Site : ISpTTSEngineSite {
    ULONGLONG bytes = 0, last_event = 0;
    bool events_in_order = true;
    int writes = 0;
    std::vector<SPEVENT> sentences;
    int skip_at = -1, abort_at = -1;   // from this many writes on
    long skip = 1, skipped = 0;
    virtual ~Site() = default;
    STDMETHODIMP QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    STDMETHODIMP_(ULONG) AddRef() override { return 1; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP AddEvents(const SPEVENT* e, ULONG n) override {
        for (ULONG i = 0; i < n; ++i) {
            if (e[i].ullAudioStreamOffset < last_event || e[i].ullAudioStreamOffset < bytes) events_in_order = false;
            last_event = e[i].ullAudioStreamOffset;
            if (e[i].eEventId == SPEI_SENTENCE_BOUNDARY) sentences.push_back(e[i]);
        }
        return S_OK;
    }
    STDMETHODIMP GetEventInterest(ULONGLONG* p) override { *p = ~0ull; return S_OK; }
    STDMETHODIMP_(DWORD) GetActions() override {
        return (abort_at >= 0 && writes >= abort_at ? SPVES_ABORT : 0u) | (skip_at >= 0 && writes >= skip_at ? SPVES_SKIP : 0u);
    }
    STDMETHODIMP Write(const void*, ULONG cb, ULONG*) override { bytes += cb; ++writes; return S_OK; }
    STDMETHODIMP GetRate(long* r) override { *r = 0; return S_OK; }
    STDMETHODIMP GetVolume(USHORT* v) override { *v = 100; return S_OK; }
    STDMETHODIMP GetSkipInfo(SPVSKIPTYPE* t, long* n) override { *t = SPVST_SENTENCE; *n = skip; return S_OK; }
    STDMETHODIMP CompleteSkip(long n) override { skipped = n; skip_at = -1; return S_OK; }
};

HRESULT speak(const std::wstring& text, Site& site, const wchar_t* voice = L"", int quick_start = 1) {
    g_settings = UserSettings{};
    g_settings.active_voice = voice;
    g_settings.quick_start = quick_start;
    g_settings.sentence_pause_ms = 0;
    g_sent.clear(); g_frames.clear(); g_connects = 0; g_lost = false;
    SPVTEXTFRAG f{};
    f.State.eAction = SPVA_Speak;
    f.State.Volume = 100;
    f.pTextStart = text.c_str();
    f.ulTextLen = static_cast<ULONG>(text.size());
    CKokoroEngine* const engine = new CKokoroEngine;
    const HRESULT hr = engine->Speak(0, GUID_NULL, nullptr, &f, &site);
    engine->Release();
    return hr;
}

const std::wstring kThree = L"One one one. Two two two. Three three three.";
} // namespace

TEST_CASE("the text is cut by the rules of the voice's language") {
    const std::wstring text = L"Hola. El Sr. Ruiz est\u00e1 aqu\u00ed.";
    Site spanish;
    REQUIRE(speak(text, spanish, L"ef_dora") == S_OK);
    REQUIRE(g_sent.size() == 2);
    CHECK(g_sent[1].text == "El Sr. Ruiz est\xC3\xA1 aqu\xC3\xAD.");
    CHECK(g_sent[1].voice_id == "ef_dora");
    CHECK(spanish.sentences.size() == 2);
}

TEST_CASE("one sentence event for a sentence, however many pieces quick start cuts it into") {
    const std::wstring first = L"When the download has finished, open the folder and run the installer from there.";
    const std::wstring text = first + L" Then restart.";
    for (const int level : {0, 1, 2}) {
        CAPTURE(level);
        Site s;
        REQUIRE(speak(text, s, L"", level) == S_OK);
        if (level == 0) CHECK(g_sent.size() == 2);
        else CHECK(g_sent.size() > 2);
        REQUIRE(s.sentences.size() == 2);
        CHECK(s.sentences[0].lParam == 0);
        CHECK(s.sentences[0].wParam == first.size());
        CHECK(s.sentences[1].lParam == static_cast<LPARAM>(first.size() + 1));
        CHECK(s.events_in_order);
    }
}

TEST_CASE("a skip goes on with the next sentence, which has its event") {
    Site s;
    s.skip_at = 2;
    REQUIRE(speak(kThree, s) == S_OK);
    CHECK(s.skipped == 1);
    REQUIRE(s.sentences.size() == 3);
    CHECK(s.sentences[1].lParam == 13);
    CHECK(s.bytes < 3 * kPieceSamples * 2);
    CHECK(s.events_in_order);
}

TEST_CASE("an abort ends the Speak: between writes, and while the host is still at work") {
    Site writing;
    writing.abort_at = 3;
    CHECK(SUCCEEDED(speak(kThree, writing)));
    CHECK(writing.writes == 3);
    Site waiting;
    waiting.abort_at = 0;
    g_silent = true;
    const ULONGLONG t0 = GetTickCount64();
    CHECK(SUCCEEDED(speak(kThree, waiting)));
    g_silent = false;
    CHECK(GetTickCount64() - t0 < 2000);
    CHECK(waiting.writes == 0);
}

TEST_CASE("a host lost at any piece is replaced once, with no audio repeated or missing") {
    for (g_lose_at = 1; g_lose_at <= 3; ++g_lose_at) {
        CAPTURE(g_lose_at);
        Site s;
        REQUIRE(speak(kThree, s) == S_OK);
        CHECK(g_connects == 2);
        CHECK(s.bytes == 3 * kPieceSamples * 2);
        CHECK(s.sentences.size() == 3);
        CHECK(s.events_in_order);
    }
    g_lose_at = 0;
}
