// End-to-end through SAPI. Needs `python build.py register-dev` (elevated) first.
// Runs as x64 and x86; each loads its own bitness of KokoroSapi.dll.
#include <windows.h>
#include <tlhelp32.h>
#include <sapi.h>
#pragma warning(push)
#pragma warning(disable : 4996)   // the SDK's sphelper.h calls the deprecated GetVersionExW
#include <sphelper.h>
#pragma warning(pop)
#include <atlbase.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include <vector>
#include "lexicon.h"
#include "paths.h"
#include "rate_map.h"
#include "settings.h"
#include "speak_plan.h"

static int g_failures = 0;
#define CHECK(cond, what) do { if (cond) std::printf("  ok   %s\n", what); else { std::printf("  FAIL %s\n", what); ++g_failures; } } while (0)

static CComPtr<ISpObjectToken> find_kokoro_token(const wchar_t* attributes) {
    CComPtr<IEnumSpObjectTokens> en;
    if (FAILED(SpEnumTokens(SPCAT_VOICES, attributes, nullptr, &en))) return nullptr;
    CComPtr<ISpObjectToken> tok;
    if (en->Next(1, &tok, nullptr) != S_OK) return nullptr;
    return tok;
}

// The token's Attributes\Name value; empty when it has none.
static std::wstring token_name(ISpObjectToken* tok) {
    CComPtr<ISpDataKey> attrs;
    CSpDynamicString name;
    if (!tok || FAILED(tok->OpenKey(L"Attributes", &attrs)) || FAILED(attrs->GetStringValue(L"Name", &name)) || !name.m_psz) return {};
    return name.m_psz;
}

int part1() {
    std::printf("part 1: token, UI support, engine instantiation (%zu-bit)\n", sizeof(void*) * 8);
    CComPtr<ISpObjectToken> tok = find_kokoro_token(L"Name=Kokoro TTS");
    CHECK(tok != nullptr, "token with Name=Kokoro TTS enumerated");
    if (!tok) return 1;
    { CSpDynamicString id; tok->GetId(&id); std::printf("  token id %ls\n", id.m_psz ? id.m_psz : L"?"); }
    // Name in the query too: Language alone would also match other vendors' English voices.
    CComPtr<ISpObjectToken> by409 = find_kokoro_token(L"Name=Kokoro TTS;Language=409");
    CHECK(by409 != nullptr && token_name(by409) == L"Kokoro TTS", "Name=Kokoro TTS;Language=409 finds the token named exactly Kokoro TTS");
    CComPtr<ISpObjectToken> by809 = find_kokoro_token(L"Name=Kokoro TTS;Language=809");
    CHECK(by809 != nullptr && token_name(by809) == L"Kokoro TTS", "Name=Kokoro TTS;Language=809 finds the token named exactly Kokoro TTS");
    BOOL ui = FALSE;
    CHECK(SUCCEEDED(tok->IsUISupported(SPDUI_EngineProperties, nullptr, 0, nullptr, &ui)) && ui, "IsUISupported(EngineProperties) TRUE");
    CComPtr<ISpVoice> voice;
    CHECK(SUCCEEDED(voice.CoCreateInstance(CLSID_SpVoice)), "SpVoice created");
    const ULONGLONG t0 = GetTickCount64();
    CHECK(SUCCEEDED(voice->SetVoice(tok)), "SetVoice(Kokoro TTS) succeeded (engine instantiated)");
    std::printf("  SetVoice took %llu ms\n", GetTickCount64() - t0);
    const ULONGLONG t1 = GetTickCount64();
    CHECK(SUCCEEDED(voice->Speak(L"", SPF_PURGEBEFORESPEAK, nullptr)), "empty purge Speak returns S_OK");
    CHECK(GetTickCount64() - t1 < 500, "empty Speak returned within 500 ms");
    return 0;
}

struct WavInfo { double seconds = 0; double rms = 0; };

static bool wav_info(const std::wstring& path, WavInfo& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{}; GetFileSizeEx(h, &size);
    std::vector<unsigned char> bytes(static_cast<size_t>(size.QuadPart));
    DWORD read = 0; ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr); CloseHandle(h);
    if (read < 44) return false;
    // find the "data" chunk
    size_t pos = 12; size_t data_off = 0, data_len = 0; uint32_t rate = 24000; uint16_t bits = 16, channels = 1;
    while (pos + 8 <= read) {
        const uint32_t len = *reinterpret_cast<const uint32_t*>(&bytes[pos + 4]);
        if (!memcmp(&bytes[pos], "fmt ", 4)) { channels = *reinterpret_cast<const uint16_t*>(&bytes[pos + 10]); rate = *reinterpret_cast<const uint32_t*>(&bytes[pos + 12]); bits = *reinterpret_cast<const uint16_t*>(&bytes[pos + 22]); }
        if (!memcmp(&bytes[pos], "data", 4)) { data_off = pos + 8; data_len = std::min<size_t>(len, read - data_off); break; }
        pos += 8 + len + (len & 1);
    }
    if (!data_off || bits != 16) return false;
    const size_t n = data_len / 2; const auto* s = reinterpret_cast<const int16_t*>(&bytes[data_off]);
    double acc = 0; for (size_t i = 0; i < n; ++i) acc += double(s[i]) * s[i];
    out.seconds = double(n) / channels / rate; out.rms = n ? std::sqrt(acc / n) : 0;
    return true;
}

static bool speak_to_wav(ISpVoice* voice, const wchar_t* text, const std::wstring& path, WavInfo& info) {
    CComPtr<ISpStream> stream;
    CSpStreamFormat fmt; fmt.AssignFormat(SPSF_24kHz16BitMono);   // the engine's own format: SAPI converts nothing
    if (FAILED(SPBindToFile(path.c_str(), SPFM_CREATE_ALWAYS, &stream, &fmt.FormatId(), fmt.WaveFormatExPtr()))) return false;
    if (FAILED(voice->SetOutput(stream, TRUE))) return false;
    const HRESULT hr = voice->Speak(text, SPF_DEFAULT, nullptr);
    voice->SetOutput(nullptr, TRUE);
    stream->Close();
    return SUCCEEDED(hr) && wav_info(path, info);
}

// The token's string value `name`; empty when it has none.
static std::wstring token_string(ISpObjectToken* tok, const wchar_t* name) {
    CSpDynamicString value;
    if (!tok || FAILED(tok->GetStringValue(name, &value)) || !value.m_psz) return {};
    return value.m_psz;
}

// The KokoroSapiHost.exe processes of this session whose exe is in `dir` (the registered InstallDir's bin folder).
static std::vector<DWORD> host_processes(const std::wstring& dir) {
    std::vector<DWORD> found;
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return found;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        DWORD process_session = 0;
        if (_wcsicmp(entry.szExeFile, L"KokoroSapiHost.exe") != 0 || !ProcessIdToSessionId(entry.th32ProcessID, &process_session) ||
            process_session != session) continue;
        const HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
        if (!p) continue;
        wchar_t image[MAX_PATH * 2];
        DWORD size = static_cast<DWORD>(std::size(image));
        const bool named = QueryFullProcessImageNameW(p, 0, image, &size) != FALSE;
        CloseHandle(p);
        if (named && !dir.empty() && _wcsicmp(kokoro_sapi::parent_directory(image).c_str(), dir.c_str()) == 0)
            found.push_back(entry.th32ProcessID);
    }
    CloseHandle(snapshot);
    return found;
}

static uint64_t file_size(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
    return (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
}

// What a log gained after `offset` (all of it when it rotated meanwhile and is shorter now).
static std::string read_from(const std::wstring& path, uint64_t offset) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    const uint64_t total = static_cast<uint64_t>(size.QuadPart);
    const uint64_t from = offset <= total ? offset : 0;
    LARGE_INTEGER seek{};
    seek.QuadPart = static_cast<LONGLONG>(from);
    SetFilePointerEx(h, seek, nullptr, FILE_BEGIN);
    std::string text(static_cast<size_t>(total - from), '\0');
    DWORD got = 0;
    if (!text.empty()) ReadFile(h, text.data(), static_cast<DWORD>(text.size()), &got, nullptr);
    CloseHandle(h);
    text.resize(got);
    return text;
}

static bool key_exists(const wchar_t* subkey) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    RegCloseKey(h);
    return true;
}

static void delete_key_if_empty(const wchar_t* subkey) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey, 0, KEY_READ, &h) != ERROR_SUCCESS) return;
    DWORD subkeys = 0, values = 0;
    const bool empty = RegQueryInfoKeyW(h, nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values, nullptr, nullptr,
                                        nullptr, nullptr) == ERROR_SUCCESS && subkeys == 0 && values == 0;
    RegCloseKey(h);
    if (empty) RegDeleteKeyW(HKEY_CURRENT_USER, subkey);
}

static bool write_text_file(const std::wstring& path, const char* text) {
    if (!kokoro_sapi::ensure_directory(kokoro_sapi::parent_directory(path))) return false;
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const DWORD size = static_cast<DWORD>(std::strlen(text));
    DWORD written = 0;
    const BOOL ok = WriteFile(h, text, size, &written, nullptr);
    CloseHandle(h);
    return ok && written == size;
}

// What part 2 changes of the user's own state: the HKCU VolumeBoost value (and the keys that hold it) and the lexicon.
struct UserState { std::optional<DWORD> boost; bool key_existed = false, parent_existed = false, had_lexicon = false; };

// Part 2 changes the user's real VolumeBoost value and lexicon file. This pins VolumeBoost at 100 for all of part 2
// (no level it measures depends on the user's setting), moves the user's lexicon aside (copied to
// lexicon.json.smoke-bak, never over an existing one, then deleted) so test lexicons can take its place, and puts both
// back as they were, the keys it had to create removed again, however part 2 ends. What it found is written to
// smoke-state.smoke-bak before anything changes and deleted last: a run that never got to put things back (its window
// closed, Ctrl+C) leaves that note and the lexicon backup, and the next run restores from them first.
class UserStateGuard {
public:
    UserStateGuard() {
        lexicon_ = kokoro_sapi::lexicon_path();
        backup_ = lexicon_ + L".smoke-bak";
        note_ = kokoro_sapi::join_path(kokoro_sapi::parent_directory(lexicon_), L"smoke-state.smoke-bak");
        recover();
        saved_.key_existed = key_exists(kKey);
        saved_.parent_existed = key_exists(kParentKey);
        DWORD value = 0, size = sizeof value;
        if (RegGetValueW(HKEY_CURRENT_USER, kKey, L"VolumeBoost", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS) saved_.boost = value;
        saved_.had_lexicon = kokoro_sapi::file_exists(lexicon_);
        noted_ = write_text_file(note_, note_text(saved_).c_str());
        if (saved_.had_lexicon && CopyFileW(lexicon_.c_str(), backup_.c_str(), TRUE)) {
            if (DeleteFileW(lexicon_.c_str())) backed_up_ = true;
            else DeleteFileW(backup_.c_str());
        }
        pinned_ = set_boost(100);
    }
    UserStateGuard(const UserStateGuard&) = delete;
    UserStateGuard& operator=(const UserStateGuard&) = delete;
    ~UserStateGuard() {
        put_back(saved_);
        clear_test_lexicon();
        if (backed_up_) MoveFileExW(backup_.c_str(), lexicon_.c_str(), MOVEFILE_REPLACE_EXISTING);
        DeleteFileW(note_.c_str());   // last: until here a later run can still put everything back
    }
    static bool set_boost(DWORD percent) {
        return RegSetKeyValueW(HKEY_CURRENT_USER, kKey, L"VolumeBoost", REG_DWORD, &percent, static_cast<DWORD>(sizeof percent)) == ERROR_SUCCESS;
    }
    bool ready() const { return noted_ && pinned_; }   // the note is written and VolumeBoost is 100
    bool lexicon_free() const { return !saved_.had_lexicon || backed_up_; }   // no user lexicon in the way: a test may write one
    void clear_test_lexicon() const { if (lexicon_free()) DeleteFileW(lexicon_.c_str()); }
    const std::wstring& lexicon() const { return lexicon_; }
private:
    static constexpr const wchar_t* kKey = L"Software\\Kokoro TTS\\SAPI";
    static constexpr const wchar_t* kParentKey = L"Software\\Kokoro TTS";

    // An earlier run that was interrupted: the user's lexicon back from its backup first, then what its note says.
    void recover() const {
        const bool backup = kokoro_sapi::file_exists(backup_);
        if (backup) MoveFileExW(backup_.c_str(), lexicon_.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (const std::optional<UserState> old = read_note(note_)) {
            if (!old->had_lexicon && !backup) DeleteFileW(lexicon_.c_str());   // that run's test lexicon
            put_back(*old);
        }
        DeleteFileW(note_.c_str());
    }
    static void put_back(const UserState& s) {
        if (s.boost) set_boost(*s.boost);
        else RegDeleteKeyValueW(HKEY_CURRENT_USER, kKey, L"VolumeBoost");
        if (!s.key_existed) delete_key_if_empty(kKey);
        if (!s.parent_existed) delete_key_if_empty(kParentKey);
    }
    // "<key> <parent> <lexicon> <boost>": 1 or 0 for whether each existed, then the VolumeBoost value or "-" for none.
    static std::string note_text(const UserState& s) {
        const std::string flags = {s.key_existed ? '1' : '0', ' ', s.parent_existed ? '1' : '0', ' ', s.had_lexicon ? '1' : '0', ' '};
        return flags + (s.boost ? std::to_string(*s.boost) : std::string("-")) + "\n";
    }
    static std::optional<UserState> read_note(const std::wstring& path) {
        char text[32] = {};
        const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return std::nullopt;
        DWORD got = 0;
        const BOOL ok = ReadFile(h, text, sizeof text - 1, &got, nullptr);
        CloseHandle(h);
        if (!ok || got < 7 || text[1] != ' ' || text[3] != ' ' || text[5] != ' ') return std::nullopt;
        UserState s;
        s.key_existed = text[0] == '1';
        s.parent_existed = text[2] == '1';
        s.had_lexicon = text[4] == '1';
        if (text[6] != '-') s.boost = static_cast<DWORD>(std::strtoul(text + 6, nullptr, 10));
        return s;
    }

    UserState saved_;
    bool noted_ = false, backed_up_ = false, pinned_ = false;
    std::wstring lexicon_, backup_, note_;
};

int part2() {
    std::printf("part 2: audio, rate, volume, events, abort, two voices (%zu-bit)\n", sizeof(void*) * 8);
    UserStateGuard saved;   // until part 2 ends: VolumeBoost 100 and no user lexicon; then both as they were
    CHECK(saved.ready(), "VolumeBoost pinned at 100 for part 2 (the user's value and lexicon are put back afterwards)");
    CComPtr<ISpObjectToken> tok = find_kokoro_token(L"Name=Kokoro TTS");
    CComPtr<ISpVoice> voice; voice.CoCreateInstance(CLSID_SpVoice); voice->SetVoice(tok);
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    const std::wstring base = std::wstring(tmp) + L"kokoro_smoke_" + (sizeof(void*) == 8 ? L"x64" : L"x86");
    const wchar_t* text = L"Hello from Kokoro. This is a test of the Kokoro text to speech engine, speaking through SAPI five.";

    WavInfo a{};
    const ULONGLONG t0 = GetTickCount64();
    CHECK(speak_to_wav(voice, text, base + L"_a.wav", a), "spoke to a WAV file");
    std::printf("  %.2f s of audio, rms %.0f, in %llu ms\n", a.seconds, a.rms, GetTickCount64() - t0);
    CHECK(a.seconds > 3.0 && a.seconds < 12.0, "duration between 3 and 12 s");
    CHECK(a.rms > 300, "not silent");

    voice->SetRate(5); WavInfo fast{}; CHECK(speak_to_wav(voice, text, base + L"_fast.wav", fast), "rate +5 spoken");
    voice->SetRate(-5); WavInfo slow{}; CHECK(speak_to_wav(voice, text, base + L"_slow.wav", slow), "rate -5 spoken");
    voice->SetRate(0);
    std::printf("  fast %.2f s, normal %.2f s, slow %.2f s\n", fast.seconds, a.seconds, slow.seconds);
    // The rate multiplies the user's own Speed, and the product stops at 0.5x and 2x: near an end of that there is
    // little or no difference left to hear.
    const int speed = kokoro_sapi::load_user_settings().speed;
    const float normal_speed = kokoro_sapi::kokoro_speed(speed, 0);
    if (kokoro_sapi::kokoro_speed(speed, 5) >= 1.5f * normal_speed) CHECK(fast.seconds < a.seconds * 0.8, "rate +5 is clearly shorter");
    else std::printf("  skip rate +5 is clearly shorter (the user's Speed is %d)\n", speed);
    if (kokoro_sapi::kokoro_speed(speed, -5) * 1.5f <= normal_speed) CHECK(slow.seconds > a.seconds * 1.25, "rate -5 is clearly longer");
    else std::printf("  skip rate -5 is clearly longer (the user's Speed is %d)\n", speed);

    voice->SetVolume(50); WavInfo half{}; CHECK(speak_to_wav(voice, text, base + L"_half.wav", half), "volume 50 spoken");
    voice->SetVolume(100);
    std::printf("  rms full %.0f, half %.0f\n", a.rms, half.rms);
    CHECK(half.rms > a.rms * 0.3 && half.rms < a.rms * 0.7, "volume 50 roughly halves the level");

    std::printf("  events (plays on the default device)\n");
    voice->SetOutput(nullptr, TRUE);
    const ULONGLONG interest = SPFEI(SPEI_SENTENCE_BOUNDARY) | SPFEI(SPEI_WORD_BOUNDARY) | SPFEI(SPEI_TTS_BOOKMARK) | SPFEI(SPEI_END_INPUT_STREAM);
    voice->SetInterest(interest, interest);
    voice->SetNotifyWin32Event();
    CHECK(SUCCEEDED(voice->Speak(L"One two three. <bookmark mark=\"42\"/> Four five.", SPF_ASYNC | SPF_IS_XML, nullptr)), "async XML speak started");
    int sentences = 0, words = 0, bookmarks = 0; bool ended = false; ULONGLONG last_word_offset = 0; bool increasing = true; std::wstring mark;
    const ULONGLONG deadline = GetTickCount64() + 30000;
    while (!ended && GetTickCount64() < deadline) {
        voice->WaitForNotifyEvent(100);
        CSpEvent ev;
        while (ev.GetFrom(voice) == S_OK) {
            if (ev.eEventId == SPEI_SENTENCE_BOUNDARY) ++sentences;
            else if (ev.eEventId == SPEI_WORD_BOUNDARY) { ++words; if (ev.ullAudioStreamOffset < last_word_offset) increasing = false; last_word_offset = ev.ullAudioStreamOffset; }
            else if (ev.eEventId == SPEI_TTS_BOOKMARK) { ++bookmarks; mark = ev.String() ? ev.String() : L""; CHECK(ev.wParam == 42, "bookmark wParam is the number"); }
            else if (ev.eEventId == SPEI_END_INPUT_STREAM) ended = true;
        }
    }
    std::printf("  sentences %d, words %d, bookmarks %d (%ls), ended %d\n", sentences, words, bookmarks, mark.c_str(), ended);
    CHECK(ended, "end of stream arrived");
    CHECK(sentences >= 2, "at least two sentence events");
    CHECK(words == 5, "five word events");
    CHECK(increasing, "word offsets never decrease");
    CHECK(bookmarks == 1 && mark == L"42", "bookmark event with its string");

    // A bookmark inside a sentence: the fragments around it make one sentence piece (one sentence event, where an
    // engine speaking each fragment as its own piece gives two), and the bookmark fires inside that piece's audio,
    // with the word after it. The offsets follow from the engine's placement, so the check is exact. It plays on the
    // default device, on a voice of its own (offsets from 0): SAPI delivers no events at all, not even the end of
    // the stream, when the output is a file stream (measured, for Microsoft's voices too).
    std::printf("  a bookmark inside a sentence (plays on the default device)\n");
    {
        CComPtr<ISpVoice> mark_voice; mark_voice.CoCreateInstance(CLSID_SpVoice); mark_voice->SetVoice(tok);
        mark_voice->SetInterest(interest, interest);
        mark_voice->SetNotifyWin32Event();
        const bool started = SUCCEEDED(mark_voice->Speak(L"One two three four, <bookmark mark=\"1\"/>five six seven eight.", SPF_ASYNC | SPF_IS_XML, nullptr));
        int mark_sentences = 0, marks = 0; bool mark_ended = false; std::wstring mark_name;
        ULONGLONG sentence_at = 0, mark_at = 0, end_at = 0;
        std::vector<ULONGLONG> word_at;
        const ULONGLONG mark_deadline = GetTickCount64() + 30000;
        while (started && !mark_ended && GetTickCount64() < mark_deadline) {
            mark_voice->WaitForNotifyEvent(100);
            CSpEvent ev;
            while (ev.GetFrom(mark_voice) == S_OK) {
                if (ev.eEventId == SPEI_SENTENCE_BOUNDARY) { ++mark_sentences; sentence_at = ev.ullAudioStreamOffset; }
                else if (ev.eEventId == SPEI_WORD_BOUNDARY) word_at.push_back(ev.ullAudioStreamOffset);
                else if (ev.eEventId == SPEI_TTS_BOOKMARK) { ++marks; mark_at = ev.ullAudioStreamOffset; mark_name = ev.String() ? ev.String() : L""; }
                else if (ev.eEventId == SPEI_END_INPUT_STREAM) { mark_ended = true; end_at = ev.ullAudioStreamOffset; }
            }
        }
        std::printf("  sentences %d at %llu, words %zu at", mark_sentences, sentence_at, word_at.size());
        for (const ULONGLONG at : word_at) std::printf(" %llu", at);
        std::printf(", bookmarks %d (%ls) at %llu, end at %llu\n", marks, mark_name.c_str(), mark_at, end_at);
        CHECK(started && mark_ended, "end of stream arrived");
        // The user's QuickStart may cut this sentence (level 2 does): the pieces of the same text without the bookmark.
        std::vector<kokoro_sapi::PlanItem> mark_plan(1);
        mark_plan[0].text = L"One two three four, five six seven eight.";
        mark_plan[0].src_length = static_cast<ULONG>(mark_plan[0].text.size());
        const int mark_pieces = static_cast<int>(kokoro_sapi::build_steps(
            mark_plan, 200, kokoro_sapi::quick_start_cut(kokoro_sapi::load_user_settings().quick_start, "en-US")).size());
        CHECK(mark_sentences == mark_pieces, "the bookmark does not split the sentence: as many sentence events as without it");
        CHECK(word_at.size() == 8 && std::is_sorted(word_at.begin(), word_at.end()), "eight word events, offsets never decrease");
        CHECK(marks == 1 && mark_name == L"1" && mark_at > 0 && mark_at < end_at, "one bookmark event, inside the sentence's audio");
        CHECK(word_at.size() == 8 && marks == 1 && mark_at == word_at[4], "the bookmark fires with the fifth word");
    }

    // QuickStart (spec 3.4b C): a Speak's first sentence is spoken as the pieces build_steps cuts it into for the
    // stored level (the first after its first clause here). One sentence event per piece (one when QuickStart is off),
    // and the words of all pieces in order: twelve events whose offsets rise across the cuts.
    std::printf("  a first sentence cut at its first clause (plays on the default device)\n");
    {
        const int quick_start = kokoro_sapi::load_user_settings().quick_start;   // what the engine reads
        const wchar_t kCutText[] = L"When the download has finished, open the folder and run the installer.";
        std::vector<kokoro_sapi::PlanItem> cut_plan(1);
        cut_plan[0].text = kCutText;
        cut_plan[0].src_length = static_cast<ULONG>(cut_plan[0].text.size());
        const int expected_pieces = static_cast<int>(
            kokoro_sapi::build_steps(cut_plan, 200, kokoro_sapi::quick_start_cut(quick_start, "en-US")).size());
        CComPtr<ISpVoice> cut_voice; cut_voice.CoCreateInstance(CLSID_SpVoice); cut_voice->SetVoice(tok);
        cut_voice->SetInterest(interest, interest);
        cut_voice->SetNotifyWin32Event();
        const bool started = SUCCEEDED(cut_voice->Speak(kCutText, SPF_ASYNC, nullptr));
        int cut_sentences = 0; bool cut_ended = false;
        std::vector<ULONGLONG> word_at;
        const ULONGLONG cut_deadline = GetTickCount64() + 30000;
        while (started && !cut_ended && GetTickCount64() < cut_deadline) {
            cut_voice->WaitForNotifyEvent(100);
            CSpEvent ev;
            while (ev.GetFrom(cut_voice) == S_OK) {
                if (ev.eEventId == SPEI_SENTENCE_BOUNDARY) ++cut_sentences;
                else if (ev.eEventId == SPEI_WORD_BOUNDARY) word_at.push_back(ev.ullAudioStreamOffset);
                else if (ev.eEventId == SPEI_END_INPUT_STREAM) cut_ended = true;
            }
        }
        SPVOICESTATUS status{};
        const bool spoke = started && cut_ended && SUCCEEDED(cut_voice->GetStatus(&status, nullptr)) && SUCCEEDED(status.hrLastResult);
        std::printf("  QuickStart %d: sentences %d (expected %d), words %zu at", quick_start, cut_sentences, expected_pieces, word_at.size());
        for (const ULONGLONG at : word_at) std::printf(" %llu", at);
        std::printf(", ended %d, last result 0x%08lX\n", cut_ended ? 1 : 0, static_cast<unsigned long>(status.hrLastResult));
        CHECK(spoke, "the speak succeeded and its stream ended");
        CHECK(cut_sentences == expected_pieces, "one sentence event per piece build_steps cuts the sentence into");
        CHECK(word_at.size() == 12 && std::adjacent_find(word_at.begin(), word_at.end(),
                                                          [](ULONGLONG a, ULONGLONG b) { return b <= a; }) == word_at.end(),
              "twelve word events, offsets rising");
    }

    std::printf("  volume boost and speech text rules\n");
    {
        WavInfo b100{}, b200{}, b0{};
        CHECK(UserStateGuard::set_boost(100) && speak_to_wav(voice, text, base + L"_boost100.wav", b100), "VolumeBoost 100 spoken");
        CHECK(UserStateGuard::set_boost(200) && speak_to_wav(voice, text, base + L"_boost200.wav", b200), "VolumeBoost 200 spoken");
        CHECK(UserStateGuard::set_boost(0) && speak_to_wav(voice, text, base + L"_boost0.wav", b0), "VolumeBoost 0 spoken");
        UserStateGuard::set_boost(100);   // pinned again for the rest of part 2
        std::printf("  rms at VolumeBoost 100 %.0f, 200 %.0f (x%.2f), 0 %.1f; lengths %.2f, %.2f, %.2f s\n", b100.rms, b200.rms,
                    b100.rms > 0 ? b200.rms / b100.rms : 0.0, b0.rms, b100.seconds, b200.seconds, b0.seconds);
        CHECK(b100.rms > 300 && b200.rms >= 1.3 * b100.rms, "VolumeBoost 200 is at least 1.3x the level of 100");
        CHECK(b0.rms < 30 && b0.seconds > 1.0, "VolumeBoost 0 is silence (the audio still runs)");
        CHECK(saved.lexicon_free(), "no user lexicon in the way (backed up when there is one)");
        if (saved.lexicon_free()) {
            // Five long words: "A zebra." alone varies from 0.8 to 1.25 s between runs (four words gave a worst ratio
            // of 1.9, five 2.4; measured 2026-10-25).
            WavInfo plain{}, replaced{};
            CHECK(speak_to_wav(voice, L"A zebra.", base + L"_zebra.wav", plain), "\"A zebra.\" spoken without a lexicon");
            CHECK(write_text_file(saved.lexicon(), "{\"version\": 1, \"replacements\": [{\"from\": \"zebra\", "
                                                   "\"to\": \"elephant walrus hippopotamus rhinoceros crocodile\", \"whole_word\": true}]}"),
                  "test lexicon written");
            CHECK(speak_to_wav(voice, L"A zebra.", base + L"_zebra_lexicon.wav", replaced), "\"A zebra.\" spoken with the test lexicon");
            std::printf("  \"A zebra.\" %.2f s without the lexicon, %.2f s with it (x%.2f)\n", plain.seconds, replaced.seconds,
                        plain.seconds > 0 ? replaced.seconds / plain.seconds : 0.0);
            CHECK(plain.seconds > 0.3 && replaced.seconds >= 1.6 * plain.seconds, "the lexicon's replacement is spoken (at least 1.6x as long)");
            saved.clear_test_lexicon();

            // A piece the text rules leave with nothing to say (a link alone, links skipped) is never sent: no audio, so
            // the stream ends at offset 0, and no sentence event, but its bookmark still fires. On the default device
            // (events), on a voice of its own (offsets from 0).
            std::printf("  a piece the text rules leave silent (default device)\n");
            CHECK(write_text_file(saved.lexicon(), "{\"version\": 1, \"links\": \"skip\"}"), "test lexicon with links skipped written");
            CComPtr<ISpVoice> skip_voice; skip_voice.CoCreateInstance(CLSID_SpVoice); skip_voice->SetVoice(tok);
            skip_voice->SetInterest(interest, interest);
            skip_voice->SetNotifyWin32Event();
            const bool skip_started = SUCCEEDED(skip_voice->Speak(L"<bookmark mark=\"m\"/>https://example.com", SPF_ASYNC | SPF_IS_XML, nullptr));
            int skip_sentences = 0, skip_words = 0, skip_marks = 0; bool skip_ended = false; std::wstring skip_mark;
            ULONGLONG skip_end_at = 0;
            const ULONGLONG skip_deadline = GetTickCount64() + 30000;
            while (skip_started && !skip_ended && GetTickCount64() < skip_deadline) {
                skip_voice->WaitForNotifyEvent(100);
                CSpEvent ev;
                while (ev.GetFrom(skip_voice) == S_OK) {
                    if (ev.eEventId == SPEI_SENTENCE_BOUNDARY) ++skip_sentences;
                    else if (ev.eEventId == SPEI_WORD_BOUNDARY) ++skip_words;
                    else if (ev.eEventId == SPEI_TTS_BOOKMARK) { ++skip_marks; skip_mark = ev.String() ? ev.String() : L""; }
                    else if (ev.eEventId == SPEI_END_INPUT_STREAM) { skip_ended = true; skip_end_at = ev.ullAudioStreamOffset; }
                }
            }
            std::printf("  sentences %d, words %d, bookmarks %d (%ls), end at %llu\n", skip_sentences, skip_words, skip_marks,
                        skip_mark.c_str(), skip_end_at);
            CHECK(skip_started && skip_ended && skip_end_at == 0, "end of stream at offset 0: nothing was spoken");
            CHECK(skip_marks == 1 && skip_mark == L"m", "one bookmark event, m");
            CHECK(skip_sentences == 0, "no sentence event");
            saved.clear_test_lexicon();
        }
    }

    std::printf("  abort\n");
    std::wstring longtext; for (int i = 0; i < 12; ++i) longtext += L"This sentence is here to make the utterance long enough to interrupt. ";
    voice->Speak(longtext.c_str(), SPF_ASYNC, nullptr);
    Sleep(1500);
    const ULONGLONG ta = GetTickCount64();
    voice->Speak(nullptr, SPF_PURGEBEFORESPEAK, nullptr);
    voice->WaitUntilDone(5000);
    const ULONGLONG stop_ms = GetTickCount64() - ta;
    std::printf("  stop took %llu ms\n", stop_ms);
    CHECK(stop_ms < 500, "purge stopped speech within 500 ms");

    std::printf("  the voice host is killed in the middle of an utterance (plays on the default device)\n");
    {
        const std::wstring log = kokoro_sapi::join_path(kokoro_sapi::local_app_data_dir(), L"Kokoro TTS\\logs\\sapi.log");
        const std::wstring hosts_dir = kokoro_sapi::join_path(token_string(tok, L"InstallDir"), L"bin");
        const uint64_t log_before = file_size(log);
        std::wstring four; for (int i = 0; i < 4; ++i) four += L"This sentence is here to make the utterance long enough to interrupt. ";
        CHECK(SUCCEEDED(voice->Speak(four.c_str(), SPF_ASYNC, nullptr)), "async speak of four sentences started");
        // Deterministic: the host is there (it may still be starting) and the voice is speaking before the kill.
        const ULONGLONG kill_deadline = GetTickCount64() + 15000;
        std::vector<DWORD> hosts;
        bool speaking = false;
        while (GetTickCount64() < kill_deadline && (hosts.empty() || !speaking)) {
            hosts = host_processes(hosts_dir);
            SPVOICESTATUS status{};
            speaking = SUCCEEDED(voice->GetStatus(&status, nullptr)) && status.dwRunningState == SPRS_IS_SPEAKING;
            Sleep(50);
        }
        Sleep(1000);   // a second into the first sentence: the next ones are on their way from the host
        int killed = 0;
        for (const DWORD pid : hosts) {
            const HANDLE p = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
            if (p && TerminateProcess(p, 9)) { WaitForSingleObject(p, 5000); ++killed; }
            if (p) CloseHandle(p);
        }
        std::printf("  %zu host(s) under %ls, %d killed\n", hosts.size(), hosts_dir.c_str(), killed);
        CHECK(speaking && killed > 0, "the host was killed while the voice spoke");
        const ULONGLONG tk = GetTickCount64();
        const HRESULT done = voice->WaitUntilDone(30000);
        const ULONGLONG rest_ms = GetTickCount64() - tk;
        std::printf("  the utterance ended %llu ms after the kill (0x%08lX)\n", rest_ms, static_cast<unsigned long>(done));
        CHECK(done == S_OK, "the utterance still ends (WaitUntilDone within 30 s)");
        // Three more sentences are about ten seconds of speech; an engine that gave up would stop within a couple.
        CHECK(rest_ms >= 5000, "the rest of the utterance was spoken through a new host (at least 5 s more)");
        // Read before the next speak: only the interrupted utterance's own reconnect counts.
        const std::string added = read_from(log, log_before);
        CHECK(added.find("reconnect") != std::string::npos, "sapi.log has a new line about reconnecting");
        WavInfo after{};
        CHECK(speak_to_wav(voice, text, base + L"_after_kill.wav", after) && after.seconds >= 1.0, "the next speak has at least 1 s of audio");
        std::printf("  %.2f s after the kill\n", after.seconds);
    }

    std::printf("  two voices in one process\n");
    CComPtr<ISpVoice> v2; v2.CoCreateInstance(CLSID_SpVoice); v2->SetVoice(tok);
    WavInfo b1{}, b2{};
    CHECK(speak_to_wav(voice, L"Voice one speaking.", base + L"_v1.wav", b1) && b1.seconds > 0.5, "first voice spoke");
    CHECK(speak_to_wav(v2, L"Voice two speaking.", base + L"_v2.wav", b2) && b2.seconds > 0.5, "second voice spoke");
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) { std::printf("CoInitializeEx failed\n"); return 2; }
    int rc = part1();
    if (rc == 0 && !(argc > 1 && !wcscmp(argv[1], L"--part1"))) rc = part2();
    CoUninitialize();
    std::printf(g_failures ? "SMOKE FAIL (%d)\n" : "SMOKE PASS\n", g_failures);
    return g_failures ? 1 : rc;
}
