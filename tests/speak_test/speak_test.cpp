// The engine's Speak, the real src/engine/speak.cpp, between a SAPI site and a voice host that are both fakes of this
// file: what it asks the host to say in which language, its events, skip, abort and a lost host, without SAPI, a
// registered voice, the pipe or the model. The build renames load_user_settings and log_dir for both files, so neither the user's
// settings nor their log are touched.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include "engine.h"
#include <algorithm>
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
std::vector<int> g_lose_more;      // the host goes away on these requests too (1-based)
std::string g_poison;              // the host goes away whenever it is asked to say this
std::string g_answers;             // what the host does with each request, in order: 'e' an ERROR and DONE 2, 'c' DONE 1
                                   // (cancelled), anything else, and every request after these, its audio
bool g_stuck_frame = false;        // the host stops in the middle of a frame: a read's timeout, which is for the first
                                   // byte only, no longer ends it (PipeStream::read_frame)
bool g_hang_second = false;        // only the first request is answered
bool g_unbounded_read = false;     // such a read had no way out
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
    const int n = static_cast<int>(g_sent.size());
    if (n == g_lose_at || std::count(g_lose_more.begin(), g_lose_more.end(), n) || (!g_poison.empty() && r.text == g_poison)) {
        g_lost = true;
        return true;
    }
    if (g_silent || (g_hang_second && n > 1)) return true;
    const char answer = static_cast<size_t>(n) <= g_answers.size() ? g_answers[static_cast<size_t>(n) - 1] : 'a';
    if (answer == 'e') g_frames.push_back({proto::MsgType::Error, proto::encode_error({r.request_id, proto::kErrSynthesis, "the model gave nothing"})});
    if (answer == 'e' || answer == 'c') {
        g_frames.push_back({proto::MsgType::Done, proto::encode_done({r.request_id, answer == 'e' ? proto::kDoneError : proto::kDoneCancelled})});
        return true;
    }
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
    if (g_stuck_frame && g_frames.empty()) {
        for (const ULONGLONG t0 = GetTickCount64(); GetTickCount64() - t0 < 3000; Sleep(1))
            if (should_abort && should_abort()) return PipeStream::ReadStatus::Aborted;
        g_unbounded_read = true;
        return PipeStream::ReadStatus::Closed;
    }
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
    std::vector<std::wstring> bookmarks;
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
            if (e[i].eEventId == SPEI_TTS_BOOKMARK) bookmarks.push_back(reinterpret_cast<const wchar_t*>(e[i].lParam));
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

HRESULT speak(const SPVTEXTFRAG* frags, Site& site, const wchar_t* voice = L"", int quick_start = 1) {
    g_settings = UserSettings{};
    g_settings.active_voice = voice;
    g_settings.quick_start = quick_start;
    g_settings.sentence_pause_ms = 0;
    g_sent.clear(); g_frames.clear(); g_connects = 0; g_lost = false;
    CKokoroEngine* const engine = new CKokoroEngine;
    const HRESULT hr = engine->Speak(0, GUID_NULL, nullptr, frags, &site);
    engine->Release();
    return hr;
}

SPVTEXTFRAG fragment(SPVACTIONS action, const std::wstring& text) {
    SPVTEXTFRAG f{};
    f.State.eAction = action;
    f.State.Volume = 100;
    f.pTextStart = text.c_str();
    f.ulTextLen = static_cast<ULONG>(text.size());
    return f;
}

HRESULT speak(const std::wstring& text, Site& site, const wchar_t* voice = L"", int quick_start = 1) {
    const SPVTEXTFRAG f = fragment(SPVA_Speak, text);
    return speak(&f, site, voice, quick_start);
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

TEST_CASE("a long Speak outlives every host it loses, as long as it gets on in between") {
    g_lose_more = {1, 4, 7};   // each loss is of a piece that the next host says
    Site s;
    CHECK(speak(kThree + L" Four four four.", s) == S_OK);
    g_lose_more.clear();
    CHECK(s.bytes == 4 * kPieceSamples * 2);
    CHECK(s.sentences.size() == 4);
    CHECK(s.events_in_order);
}

TEST_CASE("a piece that no host survives is left out, and the rest is spoken") {
    for (const std::string poison : {"One one one.", "Two two two."}) {
        CAPTURE(poison);
        const std::wstring one = L"One one one. ", two = L"Two two two. ", three = L"Three three three.", a = L"a", b = L"b";
        SPVTEXTFRAG f5 = fragment(SPVA_Speak, three);
        SPVTEXTFRAG f4 = fragment(SPVA_Bookmark, b); f4.pNext = &f5;
        SPVTEXTFRAG f3 = fragment(SPVA_Speak, two); f3.pNext = &f4;
        SPVTEXTFRAG f2 = fragment(SPVA_Bookmark, a); f2.pNext = &f3;
        SPVTEXTFRAG f1 = fragment(SPVA_Speak, one); f1.pNext = &f2;
        g_poison = poison;
        Site s;
        CHECK(speak(&f1, s) == S_OK);
        g_poison.clear();
        CHECK(s.bytes == 2 * kPieceSamples * 2);
        CHECK(s.bookmarks == std::vector<std::wstring>{L"a", L"b"});
        CHECK(s.events_in_order);
    }
}

TEST_CASE("a host that dies of everything ends the Speak with an error") {
    g_lose_more = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    Site s;
    CHECK(FAILED(speak(kThree + L" Four four four. Five five five. Six six six.", s)));
    g_lose_more.clear();
    CHECK(g_connects <= 4);
    CHECK(s.bytes == 0);
}

TEST_CASE("a Speak whose every piece the host reported an error for fails, once its bookmarks have fired") {
    const std::wstring one = L"One one one. ", two = L"Two two two. ", three = L"Three three three.", a = L"a", b = L"b";
    SPVTEXTFRAG f5 = fragment(SPVA_Bookmark, b);
    SPVTEXTFRAG f4 = fragment(SPVA_Speak, three); f4.pNext = &f5;
    SPVTEXTFRAG f3 = fragment(SPVA_Speak, two); f3.pNext = &f4;
    SPVTEXTFRAG f2 = fragment(SPVA_Bookmark, a); f2.pNext = &f3;
    SPVTEXTFRAG f1 = fragment(SPVA_Speak, one); f1.pNext = &f2;
    const auto outcome = [&](const char* answers) {
        CAPTURE(answers);
        g_answers = answers;
        Site s;
        const HRESULT hr = speak(&f1, s);
        g_answers.clear();
        CHECK(g_sent.size() == 3);
        CHECK(s.bookmarks == std::vector<std::wstring>{L"a", L"b"});
        CHECK(s.events_in_order);
        CHECK(s.bytes == static_cast<ULONGLONG>(std::count(answers, answers + 3, 'a')) * kPieceSamples * 2);
        return hr;
    };
    CHECK(outcome("eee") == E_FAIL);
    CHECK(outcome("ece") == E_FAIL);   // a cancelled piece was not spoken either
    CHECK(outcome("eea") == S_OK);     // one spoken piece is enough
    CHECK(outcome("aee") == S_OK);
    CHECK(outcome("ccc") == S_OK);     // cancelled pieces alone are no failure
}

TEST_CASE("a Speak that was aborted or skipped, or had nothing to say, does not fail over the host's errors") {
    g_answers = "eee";
    Site aborted;
    aborted.abort_at = 0;
    CHECK(SUCCEEDED(speak(kThree, aborted)));
    // The first piece fails; the skip, taken in the silence after it, drops the two others.
    const std::wstring one = L"One one one.", empty, rest = L"Two two two. Three three three.";
    SPVTEXTFRAG f3 = fragment(SPVA_Speak, rest);
    SPVTEXTFRAG f2 = fragment(SPVA_Silence, empty); f2.State.SilenceMSecs = 500; f2.pNext = &f3;
    SPVTEXTFRAG f1 = fragment(SPVA_Speak, one); f1.pNext = &f2;
    Site skipped;
    skipped.skip_at = 1;
    skipped.skip = 3;
    CHECK(speak(&f1, skipped) == S_OK);
    CHECK(skipped.skipped == 3);
    // A word of 24 letters is left out by the text rules: silent, never sent. Alone it is no failure; beside an error it
    // is no spoken piece.
    const std::wstring silent = L"abcdefghijklmnopqrstuvwx";
    Site nothing;
    CHECK(speak(silent, nothing) == S_OK);
    CHECK(g_sent.empty());
    Site with_error;
    CHECK(speak(silent + L"\nOne one one.", with_error) == E_FAIL);
    g_answers.clear();
}

TEST_CASE("an abort is not held up by a host that stopped in the middle of a frame") {
    Site s;
    s.abort_at = 3;   // the second request is in flight, cancelled, and its DONE never comes
    g_stuck_frame = true;
    g_hang_second = true;
    const ULONGLONG t0 = GetTickCount64();
    CHECK(SUCCEEDED(speak(kThree, s)));
    g_stuck_frame = g_hang_second = false;
    CHECK_FALSE(g_unbounded_read);
    CHECK(GetTickCount64() - t0 < 2000);
}

TEST_CASE("a skip past the last sentence ends the Speak: no silence after it, but its bookmarks") {
    const std::wstring text = L"One one one. ", empty, last = L"last";
    SPVTEXTFRAG f3 = fragment(SPVA_Bookmark, last);
    SPVTEXTFRAG f2 = fragment(SPVA_Silence, empty); f2.State.SilenceMSecs = 10000; f2.pNext = &f3;
    SPVTEXTFRAG f1 = fragment(SPVA_Speak, text); f1.pNext = &f2;
    Site s;
    s.skip_at = 2;
    s.skip = 5;
    CHECK(speak(&f1, s) == S_OK);
    CHECK(s.skipped == 1);
    CHECK(s.writes == 2);
    CHECK(s.bookmarks == std::vector<std::wstring>{L"last"});
    Site one;   // a skip that can be done in full leaves the silence
    one.skip_at = 2;
    CHECK(speak(&f1, one) == S_OK);
    CHECK(one.bytes > 10 * 48000);
}
