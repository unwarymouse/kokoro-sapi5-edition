// Drives a real KokoroSapiHost.exe over its pipe. Usage:
//   host_test --host <KokoroSapiHost.exe> --model-dir <dir> --espeak-data <dir>
// Sections 1 to 12 run on a host with --backend stub (src/host/synth_backend.h): silence, 50 ms per code point at
// 24 kHz divided by the speed, in chunks of 200 ms, so their sample counts are exact. Sections 13 to 16 run on hosts
// with the Kokoro backend (the default): the thread pool, the cancel of a running inference and the working set are
// the model's. The model's own output is checked by kokoro_test.
#include <windows.h>
#include <aclapi.h>
#include <psapi.h>   // GetProcessMemoryInfo: K32GetProcessMemoryInfo in kernel32 (PSAPI_VERSION 2)
#include <sddl.h>
#include <tlhelp32.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "host_client.h"
#include "paths.h"
#include "pipe_io.h"
#include "rate_map.h"
#include "synth_tuning.h"
#include "utf.h"

using namespace kokoro_sapi;
using namespace kokoro_sapi::proto;

// One sentence with no comma or full stop: one long inference, for the cancel checks.
static const char kLong[] =
    "this single sentence goes on and on without any comma or full stop so that the voice model has to "
    "render every word of it in one long inference that takes many times longer than the moment the test "
    "waits before it asks the synthesizer to stop and then measures how quickly the call returns to it "
    "and whether the next sentence still works after that";

static int g_failures = 0;
static int g_skipped = 0;   // timing sections skipped (too fast a machine, a host that never got going): the last line
#define CHECK(cond, what) do { if (cond) std::printf("  ok   %s\n", what); else { std::printf("  FAIL %s\n", what); ++g_failures; } } while (0)

struct Collected { std::vector<AudioFrame> audio; DoneMsg done{}; bool got_done = false; std::wstring error; };

// Reads frames until request `id`'s DONE or the timeout; cancel_after_first_audio sends its CANCEL on the first AUDIO.
static Collected collect(HostClient& c, uint32_t id, bool cancel_after_first_audio, DWORD timeout_ms) {
    Collected out;
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    bool cancelled = false;
    while (GetTickCount64() < deadline) {
        Frame f;
        const auto st = c.read(f, 500);
        if (st == PipeStream::ReadStatus::Timeout) continue;
        if (st != PipeStream::ReadStatus::Ok) { out.error = L"pipe closed"; return out; }
        if (f.type == MsgType::Audio) {
            AudioFrame a; if (decode_audio(f.payload, a) && a.request_id == id) out.audio.push_back(std::move(a));
            if (cancel_after_first_audio && !cancelled) { c.send_cancel(id); cancelled = true; }
        } else if (f.type == MsgType::Done) {
            DoneMsg d; if (decode_done(f.payload, d) && d.request_id == id) { out.done = d; out.got_done = true; return out; }
        } else if (f.type == MsgType::Error) {
            ErrorMsg e; decode_error(f.payload, e); std::printf("  host error %d: %s\n", e.code, e.message.c_str());
        }
    }
    out.error = L"timeout";
    return out;
}

constexpr char kVoice[] = "af_heart";   // the catalogue's default voice

// The working set limit of a Kokoro host at rest (section 16), in MB: measured 383 MB on 2026-12-18 before the English
// lexicons, 423 MB with them (ONNX Runtime 1.32.0, one thread, after the long sentence; its peak was 875 MB): the
// model's 310 MB of weights, the runtime, the arena that shrinks after each run and the en-us lexicons (about 32 MB; the
// en-gb ones, loaded once a British voice speaks, add about 34 MB more). ONNX Runtime 1.22.0 rested at 636 MB. The
// limit leaves about 15 % for other machines and runs, and room for the second dialect; an arena that no longer shrank
// would keep much of the peak and fail it.
constexpr size_t kRestLimitMb = 500;

static Collected synth_and_collect(HostClient& c, const std::string& text, bool cancel_after_first_audio = false, DWORD timeout_ms = 30000,
                                   const std::string& voice = kVoice, float speed = 1.0f) {
    SynthRequest r; r.request_id = c.next_request_id(); r.text = text; r.voice_id = voice; r.speed = speed;
    if (!c.send_synth(r)) { Collected out; out.error = L"send failed"; return out; }
    return collect(c, r.request_id, cancel_after_first_audio, timeout_ms);
}

static bool indices_in_order(const Collected& c) {
    for (size_t i = 0; i < c.audio.size(); ++i) if (c.audio[i].chunk_index != i) return false;
    return true;
}

// What the stub backend gives `text` at `speed`: 50 ms per code point at 24 kHz, divided by the clamped speed.
static size_t stub_samples(const std::string& text, float speed = 1.0f) {
    size_t points = 0;
    for (const unsigned char ch : text) points += (ch & 0xC0) != 0x80;
    return static_cast<size_t>(std::llround(static_cast<double>(points) * 50.0 * kOutputSampleRate / 1000.0 / clamp_kokoro_speed(speed)));
}
static size_t stub_chunks(const std::string& text, float speed = 1.0f) { return (stub_samples(text, speed) + 4799) / 4800; }

static size_t total_samples(const Collected& c) { size_t n = 0; for (const auto& a : c.audio) n += a.pcm.size(); return n; }
static int peak(const Collected& c) { int p = 0; for (const auto& a : c.audio) for (int16_t s : a.pcm) p = std::max(p, std::abs(static_cast<int>(s))); return p; }

static std::wstring arg(int argc, wchar_t** argv, const wchar_t* name) {
    for (int i = 1; i + 1 < argc; ++i) if (!wcscmp(argv[i], name)) return argv[i + 1];
    return L"";
}

static bool wait_exit(HANDLE process, DWORD ms, DWORD* code) {
    if (WaitForSingleObject(process, ms) != WAIT_OBJECT_0) return false;
    GetExitCodeProcess(process, code); return true;
}

// True once a host listens on `name`, polled for up to timeout_ms. A probe that opens the pipe closes it at once.
static bool wait_for_pipe(const std::wstring& name, DWORD timeout_ms) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); return true; }
        if (GetLastError() == ERROR_PIPE_BUSY) return true;   // there, with every instance taken for a moment
        if (GetTickCount64() >= deadline) return false;
        Sleep(50);
    }
}

// The host's log, where main.cpp's serve() opens it.
static std::wstring host_log_path() { return join_path(log_dir(), L"host.log"); }

// The bytes of `path` from `offset` on; empty when it cannot be read. Opened with the logger's sharing.
static std::string read_file_from(const std::wstring& path, long long offset) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::string out;
    LARGE_INTEGER size{}, at{};
    at.QuadPart = offset;
    if (GetFileSizeEx(h, &size) && size.QuadPart > offset && SetFilePointerEx(h, at, nullptr, FILE_BEGIN)) {
        out.resize(static_cast<size_t>(size.QuadPart - offset));
        DWORD n = 0;
        if (!ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &n, nullptr)) n = 0;
        out.resize(n);
    }
    CloseHandle(h);
    return out;
}

static long long file_size(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
    return static_cast<long long>(data.nFileSizeHigh) << 32 | data.nFileSizeLow;
}

// What was appended to the log at `path` since it was `from` bytes long. The logger rotates at 1 MiB (the file
// becomes <path>.1): then the rest of the old file and all of the new one.
static std::string appended_since(const std::wstring& path, long long from) {
    if (file_size(path) >= from) return read_file_from(path, from);
    return read_file_from(path + L".1", from) + read_file_from(path, 0);
}

// The first line of `text` that contains `what`, without its line break; empty when there is none.
static std::string line_with(const std::string& text, const char* what) {
    const size_t at = text.find(what);
    if (at == std::string::npos) return {};
    const size_t begin = text.rfind('\n', at), end = text.find('\n', at);
    const size_t from = begin == std::string::npos ? 0 : begin + 1;
    std::string line = text.substr(from, end == std::string::npos ? std::string::npos : end - from);
    while (!line.empty() && line.back() == '\r') line.pop_back();
    return line;
}

// The lines of `text` (a stretch of the shared host log) that process `pid` wrote: "[<pid>:" right after the
// timestamp ("2026-11-08 13:53:25.003 "). Other hosts (the user's own, another test's) log there too.
static std::string lines_of(const std::string& text, DWORD pid) {
    const std::string tag = "[" + std::to_string(pid) + ":";
    constexpr size_t kTimestamp = 24;
    std::string out;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        if (end - at > kTimestamp && text.compare(at + kTimestamp, tag.size(), tag) == 0)
            out.append(text, at, end - at).push_back('\n');
        at = end + 1;
    }
    return out;
}

// The threads of process `pid` right now; -1 when the snapshot fails.
static int thread_count(DWORD pid) {
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    int n = 0;
    THREADENTRY32 e{};
    e.dwSize = sizeof e;
    for (BOOL more = Thread32First(snap, &e); more; more = Thread32Next(snap, &e))
        if (e.th32OwnerProcessID == pid) ++n;
    CloseHandle(snap);
    return n;
}

// The processes this test started whose image is `exe_name` (connect() starts the first host itself).
static std::vector<DWORD> children_named(const wchar_t* exe_name) {
    std::vector<DWORD> out;
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    for (BOOL more = Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e))
        if (e.th32ParentProcessID == GetCurrentProcessId() && _wcsicmp(e.szExeFile, exe_name) == 0) out.push_back(e.th32ProcessID);
    CloseHandle(snap);
    return out;
}

int wmain(int argc, wchar_t** argv) {
    HostLocation loc;
    loc.host_exe = arg(argc, argv, L"--host"); loc.model_dir = arg(argc, argv, L"--model-dir");
    loc.espeak_data = arg(argc, argv, L"--espeak-data");
    if (loc.host_exe.empty() || loc.model_dir.empty() || loc.espeak_data.empty()) { std::printf("usage: see file header\n"); return 3; }
    loc.pipe_override = L"\\\\.\\pipe\\KokoroTTS.hosttest." + std::to_wstring(GetCurrentProcessId());
    // Every host this test starts copies `loc`, so each ends 30 s after its last client leaves (section 9 sets its
    // own): a run that fails before its shutdowns leaves no host holding the built exe for the default ten minutes.
    // Each host keeps a client connected from its first use to its shutdown, so no section waits that long on one.
    loc.idle_seconds = 30;
    // The hosts of sections 13 to 16 copy `model_host`: the Kokoro backend, the host's default.
    const HostLocation model_host = loc;
    loc.backend = L"stub";

    const std::wstring log_path = host_log_path();
    const long long log_at_start = file_size(log_path);   // section 13 reads what this test's hosts logged since

    std::printf("1. connect (spawns the host)\n");
    HostClient c; std::wstring err;
    const ULONGLONG t0 = GetTickCount64();
    const auto cr = c.connect(loc, 30000, [] { return false; }, err);
    std::printf("  connect: %d in %llu ms %ls\n", static_cast<int>(cr), GetTickCount64() - t0, err.c_str());
    CHECK(cr == HostClient::ConnectResult::Ok, "connect ok");
    if (cr != HostClient::ConnectResult::Ok) return 1;
    // Its process id, for its own lines in the shared log (section 13): the one host this test has started so far.
    const std::vector<DWORD> first_hosts = children_named(L"KokoroSapiHost.exe");
    const DWORD first_pid = first_hosts.size() == 1 ? first_hosts[0] : 0;
    CHECK(first_pid != 0, "the host connect started is this test's one child KokoroSapiHost.exe");
    CHECK(c.info().protocol_version == 2, "protocol 2");
    CHECK(c.info().sample_rate == 24000, "24000 Hz");
    CHECK(c.info().backend == "stub", "the stub backend (--backend stub)");

    std::printf("2. one sentence\n");
    const std::string hello = "Hello from Kokoro.";
    auto one = synth_and_collect(c, hello);
    CHECK(one.got_done && one.done.status == kDoneOk, "done ok");
    CHECK(!one.audio.empty() && one.audio[0].chunk_index == 0, "first chunk index 0");
    CHECK(total_samples(one) == stub_samples(hello), "50 ms per character: 0.9 s of audio");
    CHECK(peak(one) == 0, "silence (the stub backend)");
    CHECK(!one.audio.empty() && one.audio[0].sample_rate == 24000, "frames say 24000");

    std::printf("2b. every voice of the catalogue on one connection, the speed, an unknown voice\n");
    { auto emma = synth_and_collect(c, hello, false, 30000, "bf_emma");
      CHECK(emma.got_done && emma.done.status == kDoneOk && total_samples(emma) == stub_samples(hello), "another voice (bf_emma) on the same connection");
      auto upper = synth_and_collect(c, hello, false, 30000, "AF_HEART");
      CHECK(upper.got_done && upper.done.status == kDoneOk, "a voice id in another case");
      auto fast = synth_and_collect(c, hello, false, 30000, kVoice, 2.0f);
      CHECK(fast.got_done && total_samples(fast) == stub_samples(hello) / 2, "speed 2.0: half the samples");
      auto faster = synth_and_collect(c, hello, false, 30000, kVoice, 9.0f);
      CHECK(faster.got_done && total_samples(faster) == stub_samples(hello, 2.0f), "speed 9 is clamped to 2.0");
      auto slow = synth_and_collect(c, hello, false, 30000, kVoice, 0.1f);
      CHECK(slow.got_done && total_samples(slow) == stub_samples(hello, 0.5f), "speed 0.1 is clamped to 0.5");
      SynthRequest r; r.request_id = c.next_request_id(); r.text = hello; r.voice_id = "xx_nobody";
      bool got_error = false, error_code_ok = false, done_error = false, audio = false;
      if (c.send_synth(r)) {
          const ULONGLONG deadline = GetTickCount64() + 10000;
          while (GetTickCount64() < deadline) {
              Frame f;
              const auto st = c.read(f, 500);
              if (st == PipeStream::ReadStatus::Timeout) continue;
              if (st != PipeStream::ReadStatus::Ok) break;
              if (f.type == MsgType::Audio) audio = true;
              ErrorMsg e;
              if (f.type == MsgType::Error && decode_error(f.payload, e) && e.request_id == r.request_id) {
                  got_error = true;
                  error_code_ok = e.code == kErrUnknownVoice;
                  std::printf("  host error %d: %s\n", e.code, e.message.c_str());
              }
              DoneMsg d;
              if (f.type == MsgType::Done && decode_done(f.payload, d) && d.request_id == r.request_id) { done_error = d.status == kDoneError; break; }
          }
      }
      CHECK(got_error && error_code_ok && done_error && !audio, "an unknown voice: ERROR (unknown voice) and DONE 2, no audio");
      auto after = synth_and_collect(c, hello);
      CHECK(after.got_done && after.done.status == kDoneOk, "and the connection still works"); }

    std::printf("3. two sentences\n");
    const std::string pair = "This is the first sentence. And this is the second one.";
    auto two = synth_and_collect(c, pair);
    CHECK(two.got_done && two.done.status == kDoneOk, "done ok");
    CHECK(two.audio.size() >= 2 && indices_in_order(two), "two chunks or more, indices in order");
    CHECK(total_samples(two) == stub_samples(pair), "all of its audio");

    std::printf("4. cancel after the first chunk\n");
    std::string longtext; for (int i = 0; i < 10; ++i) longtext += "Sentence number " + std::to_string(i + 1) + " of a long paragraph that keeps going. ";
    // The CANCEL must reach the host before it has synthesized the rest: 40 sentences, not section 10's ten, so that
    // margin stays wide on a much faster machine or host (since 1.5, six short sentences take about 300 ms here).
    std::string cuttext; for (int i = 0; i < 40; ++i) cuttext += "Sentence number " + std::to_string(i + 1) + " of a long paragraph that keeps going. ";
    const ULONGLONG tc = GetTickCount64();
    auto cut = synth_and_collect(c, cuttext, true);
    CHECK(cut.got_done && cut.done.status == kDoneCancelled, "done cancelled");
    CHECK(GetTickCount64() - tc < 5000, "cancel honoured within 5 s");
    CHECK(total_samples(cut) < stub_samples(cuttext), "not all of it was synthesized");

    std::printf("5. empty text\n");
    auto empty = synth_and_collect(c, "   ");
    CHECK(empty.got_done && empty.done.status == kDoneOk && empty.audio.empty(), "done ok with no audio");

    std::printf("6. ping and a second request after cancel still work\n");
    CHECK(c.send_ping(), "ping sent");
    { Frame f; CHECK(c.read(f, 5000) == PipeStream::ReadStatus::Ok && f.type == MsgType::Pong, "pong"); }
    auto again = synth_and_collect(c, "Still working.");
    CHECK(again.got_done && again.done.status == kDoneOk && total_samples(again) > 4000, "synthesis after cancel");

    std::printf("7. a second host for the same pipe exits at once\n");
    { HANDLE p = nullptr; std::wstring e;
      CHECK(HostClient::spawn_host(loc, &p, e), "second host spawned");
      DWORD code = 99; CHECK(p && wait_exit(p, 10000, &code) && code == 0, "second host exited with 0");
      if (p) CloseHandle(p); }
    // The same with the product's own backend, which has not loaded ONNX Runtime when it leaves.
    { HANDLE p = nullptr; std::wstring e; HostLocation real = loc; real.backend.clear();
      CHECK(HostClient::spawn_host(real, &p, e), "second host (Kokoro backend) spawned");
      DWORD code = 99; CHECK(p && wait_exit(p, 10000, &code) && code == 0, "second host (Kokoro backend) exited with 0");
      if (p) CloseHandle(p); }

    std::printf("8. a model folder without a voice catalogue fails cleanly\n");
    { HostLocation bad = loc; bad.model_dir = loc.model_dir + L"\\does_not_exist"; bad.pipe_override = loc.pipe_override + L".bad";
      HostClient bc; std::wstring e; const auto r = bc.connect(bad, 20000, [] { return false; }, e);
      std::printf("  result %d: %ls\n", static_cast<int>(r), e.c_str());
      CHECK(r == HostClient::ConnectResult::HostFailed && !e.empty(), "HostFailed with a message");
      HANDLE p = nullptr; bad.backend.clear(); bad.pipe_override += L"2";
      CHECK(HostClient::spawn_host(bad, &p, e), "a host without a model spawned (Kokoro backend)");
      DWORD code = 99; CHECK(p && wait_exit(p, 40000, &code) && code < 16, "it exits with a code of its own, not a crash");
      std::printf("  exit code %lu\n", code);
      if (p) CloseHandle(p); }

    std::printf("9. idle exit\n");
    { HostLocation idle = loc; idle.pipe_override = loc.pipe_override + L".idle"; idle.idle_seconds = 2;
      HANDLE p = nullptr; std::wstring e; CHECK(HostClient::spawn_host(idle, &p, e), "idle host spawned");
      // Its pipe first, so connect() attaches to this host: a host connect() started would lose the race for the
      // pipe name and exit 0 at once, which would pass for an idle exit.
      CHECK(wait_for_pipe(HostClient::pipe_name(idle), 10000), "idle host's pipe is up");
      HostClient ic; const auto r = ic.connect(idle, 30000, [] { return false; }, e);
      CHECK(r == HostClient::ConnectResult::Ok, "idle host connected");
      ic.close();
      const ULONGLONG left_at = GetTickCount64();
      DWORD code = 99; const bool exited = p && wait_exit(p, 15000, &code);
      const ULONGLONG after = GetTickCount64() - left_at;
      std::printf("  exit %s %llu ms after the client left\n", exited ? "came" : "not seen", after);
      CHECK(exited && code == 0, "idle host exited with 0 within 15 s of the last client leaving");
      CHECK(exited && after + 500 >= idle.idle_seconds * 1000ull, "not before its idle time");
      if (p) CloseHandle(p); }

    std::printf("9b. a host killed in the middle of a synthesis: the client that lost it connects again at once\n");
    { // A dying host closes its pipe instances one by one, so the client may still reach another one of them.
      constexpr int kRounds = 60;
      HostLocation dying = loc; dying.pipe_override = loc.pipe_override + L".dying";
      int reconnected = 0; std::wstring e;
      for (int round = 0; round < kRounds; ++round) {
          HostClient victim, others[6];
          if (victim.connect(dying, 30000, [] { return false; }, e) != HostClient::ConnectResult::Ok) break;
          for (HostClient& o : others) o.connect(dying, 30000, [] { return false; }, e);
          const HANDLE probe = CreateFileW(dying.pipe_override.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
          ULONG pid = 0;
          if (probe != INVALID_HANDLE_VALUE) { GetNamedPipeServerProcessId(probe, &pid); CloseHandle(probe); }
          const HANDLE host = pid ? OpenProcess(PROCESS_TERMINATE, FALSE, pid) : nullptr;   // this test's own: its pipe is private
          SynthRequest r; r.request_id = victim.next_request_id(); r.text = std::string(2000, 'a'); r.voice_id = kVoice;
          victim.send_synth(r);
          Sleep(static_cast<DWORD>(round % 20));
          if (host) { TerminateProcess(host, 9); CloseHandle(host); }
          Frame f;
          while (host && victim.read(f, 5000) == PipeStream::ReadStatus::Ok) {}
          if (host && victim.connect(dying, 30000, [] { return false; }, e) == HostClient::ConnectResult::Ok) ++reconnected;
          else std::printf("  round %d: %ls\n", round, e.c_str());
      }
      std::printf("  %d of %d\n", reconnected, kRounds);
      CHECK(reconnected == kRounds, "every time a new host answered");
      HostClient last; CHECK(last.connect(dying, 30000, [] { return false; }, e) == HostClient::ConnectResult::Ok && last.send_shutdown(), "and that one is shut down");
      Frame f; last.read(f, 5000); }

    std::printf("9c. a host started by a program of idle priority that is held to one processor takes over neither\n");
    { HostLocation held = loc; held.pipe_override = loc.pipe_override + L".held"; held.idle_seconds = 2;
      held.threads = std::min(logical_processor_count(), kMaxSynthThreads);   // every processor: not raised above normal
      DWORD_PTR mine = 0, all = 0;
      GetProcessAffinityMask(GetCurrentProcess(), &mine, &all);
      const DWORD my_priority = GetPriorityClass(GetCurrentProcess());
      SetProcessAffinityMask(GetCurrentProcess(), mine & (~mine + 1));   // the lowest of them
      SetPriorityClass(GetCurrentProcess(), IDLE_PRIORITY_CLASS);
      HANDLE p = nullptr; std::wstring e;
      const bool spawned = HostClient::spawn_host(held, &p, e);
      SetPriorityClass(GetCurrentProcess(), my_priority);
      SetProcessAffinityMask(GetCurrentProcess(), mine);
      CHECK(spawned && wait_for_pipe(HostClient::pipe_name(held), 10000), "its pipe is up");
      DWORD_PTR host_mask = 0, host_all = 0;
      const bool read = p && GetProcessAffinityMask(p, &host_mask, &host_all);
      const DWORD host_priority = p ? GetPriorityClass(p) : 0;
      std::printf("  priority class 0x%lX, processors 0x%llX of 0x%llX\n", static_cast<unsigned long>(host_priority),
                  static_cast<unsigned long long>(host_mask), static_cast<unsigned long long>(host_all));
      CHECK(read && host_mask == host_all, "it may run on every processor");
      CHECK(host_priority == NORMAL_PRIORITY_CLASS || host_priority == ABOVE_NORMAL_PRIORITY_CLASS, "its priority is normal or above");
      DWORD code = 99; CHECK(p && wait_exit(p, 15000, &code) && code == 0, "it exits when idle");
      if (p) CloseHandle(p); }

    std::printf("10. a client that stops reading holds up nobody else\n");
    { HostClient a, b; std::wstring e;
      const bool both = a.connect(loc, 30000, [] { return false; }, e) == HostClient::ConnectResult::Ok &&
                        b.connect(loc, 30000, [] { return false; }, e) == HostClient::ConnectResult::Ok;
      CHECK(both, "clients A and B connected");
      if (both) {
          SynthRequest ra; ra.request_id = a.next_request_id(); ra.text = longtext; ra.voice_id = kVoice;
          const ULONGLONG ta = GetTickCount64();
          CHECK(a.send_synth(ra), "A asked for ten sentences and reads nothing for 3 s");
          Sleep(200);   // A's request is queued first
          const ULONGLONG tb = GetTickCount64();
          auto quick = synth_and_collect(b, "Hello from the other client.", false, 2500);
          const ULONGLONG b_ms = GetTickCount64() - tb;
          std::printf("  B's DONE %llu ms after its SYNTH\n", b_ms);
          CHECK(quick.got_done && quick.done.status == kDoneOk && b_ms <= 2500, "B's one sentence done within 2.5 s");
          const ULONGLONG waited = GetTickCount64() - ta;
          if (waited < 3000) Sleep(static_cast<DWORD>(3000 - waited));
          auto late = collect(a, ra.request_id, false, 30000);
          std::printf("  A read late: %zu chunks, done %d status %u\n", late.audio.size(), late.got_done ? 1 : 0, late.done.status);
          CHECK(late.got_done && late.done.status == kDoneOk && late.audio.size() == stub_chunks(longtext) && indices_in_order(late),
                "A still gets all its chunks in order and its DONE");
      } }

    std::printf("10b. clients take turns: one that queued much holds up another by one request, and is not starved itself\n");
    { const std::string passage(400, 'a');   // 20 s of audio: 100 chunks of 10 ms of work, 1 s or more
      constexpr size_t kQueued = 4;
      // Queues `texts` on `client` at once, then notes when each DONE comes.
      struct Done { uint32_t id, status; double at; };
      const auto now_ms = [] {
          LARGE_INTEGER t{}, f{};
          QueryPerformanceCounter(&t);
          QueryPerformanceFrequency(&f);
          return static_cast<double>(t.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart);
      };
      const auto queue_passages = [&](HostClient& client) {
          std::vector<uint32_t> ids;
          for (size_t i = 0; i < kQueued; ++i) {
              SynthRequest r; r.request_id = client.next_request_id(); r.text = passage; r.voice_id = kVoice;
              if (client.send_synth(r)) ids.push_back(r.request_id);
          }
          return ids;
      };
      const auto read_dones = [&](HostClient& client, size_t count) {
          std::vector<Done> out;
          const ULONGLONG deadline = GetTickCount64() + 60000;
          while (out.size() < count && GetTickCount64() < deadline) {
              Frame f; DoneMsg d;
              const auto st = client.read(f, 500);
              if (st == PipeStream::ReadStatus::Timeout) continue;
              if (st != PipeStream::ReadStatus::Ok) break;
              if (f.type == MsgType::Done && decode_done(f.payload, d)) out.push_back({d.request_id, d.status, now_ms()});
          }
          return out;
      };
      HostClient a, b; std::wstring e;
      const bool both = a.connect(loc, 30000, [] { return false; }, e) == HostClient::ConnectResult::Ok &&
                        b.connect(loc, 30000, [] { return false; }, e) == HostClient::ConnectResult::Ok;
      CHECK(both, "clients A and B connected");
      if (both) {
          const std::vector<uint32_t> ids = queue_passages(a);
          CHECK(ids.size() == kQueued, "A queued four passages");
          std::vector<Done> of_a;
          std::thread reader([&] { of_a = read_dones(a, kQueued); });
          Sleep(100);   // the host is at A's first
          CHECK(a.send_cancel(ids.back()), "and took the last one back");
          const double asked = now_ms();
          auto quick = synth_and_collect(b, "Hello from the other client.");
          const double b_at = now_ms();
          reader.join();
          CHECK(quick.got_done && quick.done.status == kDoneOk && total_samples(quick) == stub_samples("Hello from the other client."),
                "B's short text, queued behind them, is done");
          bool in_order = of_a.size() == kQueued && of_a[0].id == ids[3] && of_a[0].status == kDoneCancelled;
          for (size_t i = 1; in_order && i < kQueued; ++i) in_order = of_a[i].id == ids[i - 1] && of_a[i].status == kDoneOk;
          CHECK(in_order, "A's last is cancelled at once, its others are done, in the order it asked for them");
          if (of_a.size() == kQueued) {
              std::printf("  B waited %.0f ms; A's passages were done %.0f, %.0f and %.0f ms after B asked\n", b_at - asked,
                          of_a[1].at - asked, of_a[2].at - asked, of_a[3].at - asked);
              CHECK(b_at > of_a[1].at - 5 && b_at < of_a[2].at, "B's DONE comes after A's running request and before A's next");
          }
          // Now many clients that each come, say one thing and leave, for as long as A has something queued.
          std::atomic<bool> stop{false};
          std::mutex mutex;
          std::vector<double> others;
          std::atomic<int> unanswered{0};
          const std::vector<uint32_t> more = queue_passages(a);
          std::vector<std::thread> crowd;
          for (int i = 0; i < 6; ++i)
              crowd.emplace_back([&] {
                  while (!stop) {
                      HostClient s; std::wstring problem;
                      if (s.connect(loc, 30000, [] { return false; }, problem) != HostClient::ConnectResult::Ok) continue;
                      const auto said = synth_and_collect(s, "Hello.");
                      if (!said.got_done || said.done.status != kDoneOk) { ++unanswered; continue; }
                      std::lock_guard lock(mutex);
                      others.push_back(now_ms());
                  }
              });
          of_a = read_dones(a, kQueued);
          stop = true;
          for (std::thread& t : crowd) t.join();
          size_t most = 0;
          for (size_t i = 0; i + 1 < of_a.size(); ++i) {
              const size_t between = static_cast<size_t>(std::count_if(others.begin(), others.end(), [&](double at) { return at > of_a[i].at && at < of_a[i + 1].at; }));
              std::printf("  between A's passages %zu and %zu: %zu of the others' requests\n", i + 1, i + 2, between);
              most = std::max(most, between);
          }
          CHECK(of_a.size() == kQueued && unanswered == 0, "A's four passages are done, and every other request was answered");
          CHECK(most >= 1 && most <= 2, "the others got one turn between two of A's (two when the clocks of two readers cross)");
      } }

    std::printf("11. the host's pipe admits SYSTEM, the Administrators and this user, and nobody else\n");
    { // A probe with READ_CONTROL only: the host takes it for a client that leaves at once.
      const std::wstring name = HostClient::pipe_name(loc);
      HANDLE probe = INVALID_HANDLE_VALUE;
      for (int attempt = 0; attempt < 10 && probe == INVALID_HANDLE_VALUE; ++attempt) {
          probe = CreateFileW(name.c_str(), READ_CONTROL, 0, nullptr, OPEN_EXISTING, 0, nullptr);
          if (probe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeW(name.c_str(), 100);
          else break;
      }
      PACL dacl = nullptr; PSECURITY_DESCRIPTOR sd = nullptr;
      const DWORD rc = probe == INVALID_HANDLE_VALUE ? GetLastError()
                     : GetSecurityInfo(probe, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &sd);
      bool system = false, admins = false, user = false; int others = 0;
      for (DWORD i = 0; rc == ERROR_SUCCESS && dacl && i < dacl->AceCount; ++i) {
          ACCESS_ALLOWED_ACE* ace = nullptr;
          LPWSTR text = nullptr;
          if (!GetAce(dacl, i, reinterpret_cast<void**>(&ace)) || ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE ||
              !ConvertSidToStringSidW(&ace->SidStart, &text)) { ++others; continue; }
          const std::wstring sid = text;
          LocalFree(text);
          const bool full = (ace->Mask & FILE_ALL_ACCESS) == FILE_ALL_ACCESS;
          std::printf("  ACE %ls mask 0x%08lX\n", sid.c_str(), static_cast<unsigned long>(ace->Mask));
          if (full && sid == L"S-1-5-18") system = true;
          else if (full && sid == L"S-1-5-32-544") admins = true;
          else if (full && sid == current_user_sid()) user = true;
          else ++others;
      }
      CHECK(rc == ERROR_SUCCESS && dacl, "the DACL was read through a client handle");
      CHECK(system && admins && user, "full access for SYSTEM, the Administrators and this user");
      CHECK(others == 0, "no other ACE (no Everyone, no anonymous)");
      if (sd) LocalFree(sd);
      if (probe != INVALID_HANDLE_VALUE) CloseHandle(probe); }

    std::printf("12. a program that took the host's pipe name first gets no HELLO, and no SHUTDOWN from --shutdown\n");
    { HostLocation fake = loc; fake.pipe_override = loc.pipe_override + L".fake";
      // True when the client that came to this server instance closed its end without writing a byte.
      const auto received_nothing = [](HANDLE instance) {
          DWORD waiting = 0;
          const BOOL peeked = instance != INVALID_HANDLE_VALUE && PeekNamedPipe(instance, nullptr, 0, nullptr, &waiting, nullptr);
          const DWORD peek_error = peeked ? ERROR_SUCCESS : GetLastError();
          return peeked ? waiting == 0 : peek_error == ERROR_BROKEN_PIPE || peek_error == ERROR_PIPE_NOT_CONNECTED;
      };
      DWORD create_error = 0;
      const HANDLE server = create_pipe_instance(fake.pipe_override, true, &create_error);   // this test process, not KokoroSapiHost.exe
      CHECK(server != INVALID_HANDLE_VALUE, "fake server pipe created");
      HostClient fc; std::wstring e;
      const ULONGLONG tf = GetTickCount64();
      const auto r = fc.connect(fake, 5000, [] { return false; }, e);
      std::printf("  result %d after %llu ms: %ls\n", static_cast<int>(r), GetTickCount64() - tf, e.c_str());
      CHECK(r == HostClient::ConnectResult::HostFailed && e.find(L"another program answered") != std::wstring::npos,
            "connect fails: another program answered on the host's pipe");
      CHECK(e.find(L"(process " + std::to_wstring(GetCurrentProcessId()) + L", ") != std::wstring::npos &&
                e.find(L"host_test.exe)") != std::wstring::npos,
            "the message names the process that answered: its id and image");
      CHECK(received_nothing(server), "the fake server received nothing");
      // A second, listening instance for KokoroSapiHost.exe --shutdown, which checks the server's image before it writes.
      const HANDLE second = create_pipe_instance(fake.pipe_override, false, &create_error);
      std::wstring command = L"\"" + loc.host_exe + L"\" --shutdown --pipe " + fake.pipe_override;
      STARTUPINFOW si{}; si.cb = sizeof si;
      PROCESS_INFORMATION pi{};
      const ULONGLONG ts = GetTickCount64();
      const bool started = second != INVALID_HANDLE_VALUE &&
                           CreateProcessW(loc.host_exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
      DWORD code = 99;
      const bool exited = started && wait_exit(pi.hProcess, 15000, &code);
      const ULONGLONG shutdown_ms = GetTickCount64() - ts;
      std::printf("  --shutdown on it: exit %lu after %llu ms\n", static_cast<unsigned long>(code), shutdown_ms);
      CHECK(exited && code == 0 && shutdown_ms < 3000, "--shutdown on a server that is not KokoroSapiHost.exe returns at once (exit 0)");
      CHECK(received_nothing(second), "and sent it nothing (no SHUTDOWN)");
      if (started) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
      if (second != INVALID_HANDLE_VALUE) CloseHandle(second);
      if (server != INVALID_HANDLE_VALUE) CloseHandle(server); }

    std::printf("13. --threads, the session options and the priority\n");
    // The one-thread host also serves sections 14 to 16.
    HostLocation single = model_host; single.pipe_override = loc.pipe_override + L".t1"; single.threads = 1;
    HANDLE single_process = nullptr;
    HostClient client;
    bool single_up = false;
    { const std::string added = lines_of(appended_since(log_path, log_at_start), first_pid);   // its own lines only
      const std::string first = line_with(added, "synthesis threads: ");
      const bool automatic = first.find("(automatic") != std::string::npos;
      const bool setting = first.find("(Threads setting") != std::string::npos;
      std::printf("  the first host: %s\n", first.empty() ? "(no such log line)" : first.c_str());
      if (automatic || setting) std::printf("  its source: %s\n", automatic ? "automatic" : "the Threads setting (HKCU)");
      CHECK(!first.empty() && (automatic || setting), "the first host logged its thread count, automatic or from the Threads setting");
      CHECK(first.find(" performance cores, ") != std::string::npos && first.find(" logical processors)") != std::string::npos,
            "and the performance cores and logical processors it was chosen from");
      std::wstring e;
      CHECK(HostClient::spawn_host(single, &single_process, e), "a host with --threads 1 spawned");
      // Its pipe first, so connect() attaches to this host and not to one it would start itself (as in section 9).
      const bool listening = single_process && wait_for_pipe(HostClient::pipe_name(single), 10000);
      CHECK(listening, "its pipe is up");
      // 60 s: the host answers once the model is loaded (about 1.5 s here, longer from a cold disk).
      single_up = listening && client.connect(single, 60000, [] { return false; }, e) == HostClient::ConnectResult::Ok;
      CHECK(single_up, "connected to it");
      if (single_up) {
          std::printf("  its backend: %s\n", client.info().backend.c_str());
          CHECK(client.info().backend.starts_with("kokoro (ONNX Runtime ") &&
                    client.info().backend.find(", 1 thread; English: en-us lexicon, ") != std::string::npos,
                "the Kokoro backend, on ONNX Runtime with 1 thread, English through the en-us lexicon");
          auto again1 = synth_and_collect(client, "Hello again.");
          CHECK(again1.got_done && again1.done.status == kDoneOk && !again1.audio.empty(), "it synthesizes");
          const std::string since = lines_of(appended_since(log_path, log_at_start), GetProcessId(single_process));
          const std::string line = line_with(since, "synthesis threads: ");
          std::printf("  the second host: %s\n", line.empty() ? "(no such log line)" : line.c_str());
          CHECK(line.find("synthesis threads: 1 (--threads; ") != std::string::npos &&
                    line.find(" logical processors)") != std::string::npos,
                "it logged synthesis threads: 1 (--threads; ... logical processors)");
          const std::string session = line_with(since, "session: ");
          std::printf("  %s\n", session.empty() ? "(no session log line)" : session.c_str());
          CHECK(session.find("memory arena on") != std::string::npos && session.find("shrinks after each run") != std::string::npos,
                "it logged its session: memory arena on, shrinks after each run");
          const int logical = logical_processor_count();
          const DWORD priority = GetPriorityClass(single_process);
          std::printf("  its priority class: 0x%lX (%d logical processors here)\n", static_cast<unsigned long>(priority), logical);
          if (host_runs_above_normal(1, logical)) {
              CHECK(priority == ABOVE_NORMAL_PRIORITY_CLASS && session.ends_with("; priority above normal"),
                    "it runs at above-normal priority and logs so");
          } else {   // one logical processor: one thread uses all of it, and the host stays at normal priority
              std::printf("  one synthesis thread takes every logical processor here: the above-normal check is skipped\n");
              CHECK(priority == NORMAL_PRIORITY_CLASS &&
                        session.ends_with("; priority normal (the synthesis threads use every logical processor)"),
                    "it runs at normal priority and logs why");
          }
          // The thread count reaches ONNX Runtime: a --threads 3 host in the same state (one client, one sentence
          // done) has exactly 2 threads more, the intra-op pool beyond the calling thread.
          HostLocation triple = model_host; triple.pipe_override = loc.pipe_override + L".t3"; triple.threads = 3;
          HANDLE triple_process = nullptr;
          HostClient triple_client;
          const bool triple_up = HostClient::spawn_host(triple, &triple_process, e) && triple_process &&
                                 wait_for_pipe(HostClient::pipe_name(triple), 10000) &&
                                 triple_client.connect(triple, 60000, [] { return false; }, e) == HostClient::ConnectResult::Ok;
          CHECK(triple_up, "a host with --threads 3 spawned and connected to");
          if (triple_up) {
              auto three = synth_and_collect(triple_client, "Hello again.");
              CHECK(three.got_done && three.done.status == kDoneOk && !three.audio.empty(), "it synthesizes");
              bool all_two = true;
              for (int sample = 0; sample < 3; ++sample) {
                  if (sample > 0) Sleep(200);
                  const int one_n = thread_count(GetProcessId(single_process)), three_n = thread_count(GetProcessId(triple_process));
                  std::printf("  threads: --threads 1 host %d, --threads 3 host %d (difference %d)\n", one_n, three_n, three_n - one_n);
                  all_two = all_two && one_n > 0 && three_n == one_n + 2;
              }
              CHECK(all_two, "the --threads 3 host has exactly 2 threads more than the --threads 1 host (three samples)");
              CHECK(triple_client.send_shutdown(), "shutdown sent to the --threads 3 host");
              { Frame f; CHECK(triple_client.read(f, 5000) == PipeStream::ReadStatus::Ok && f.type == MsgType::Done, "done after shutdown"); }
              triple_client.close();
              DWORD code = 99;
              CHECK(wait_exit(triple_process, 10000, &code) && code == 0, "it exited with 0");
          }
          if (triple_process) CloseHandle(triple_process);
      } }

    std::printf("14. a CANCEL ends the synthesis that is running (on the one-thread host)\n");
    ULONGLONG long_ms = 0, short_ms = 0;
    if (single_up) {
        const ULONGLONG tl = GetTickCount64();
        auto full = synth_and_collect(client, kLong, false, 120000);
        long_ms = GetTickCount64() - tl;
        CHECK(full.got_done && full.done.status == kDoneOk && !full.audio.empty(), "the long sentence synthesizes");
        const ULONGLONG ts = GetTickCount64();
        auto quick = synth_and_collect(client, "Hello again.");
        short_ms = GetTickCount64() - ts;
        CHECK(quick.got_done && quick.done.status == kDoneOk && !quick.audio.empty(), "so does a short one");
        std::printf("  uncancelled: the long sentence %llu ms, \"Hello again.\" %llu ms\n", long_ms, short_ms);
    }
    const bool timed = single_up && long_ms >= 400;
    if (single_up && !timed) {
        std::printf("  the long sentence takes under 400 ms here: the timing checks are skipped\n");
        ++g_skipped;
    } else if (timed) {
        SynthRequest rl; rl.request_id = client.next_request_id(); rl.text = kLong; rl.voice_id = kVoice;
        SynthRequest rs; rs.request_id = client.next_request_id(); rs.text = "Hello again."; rs.voice_id = kVoice;
        bool sent = client.send_synth(rl);
        // The long sentence is one inference (under 510 tokens), so its first AUDIO comes only when it is done: it is
        // in the middle of that inference a third of its uncancelled time after the SYNTH.
        Sleep(static_cast<DWORD>(long_ms / 3));
        {
            sent = client.send_synth(rs) && sent;         // and the short one waits behind it
            sent = client.send_cancel(rl.request_id) && sent;
            const ULONGLONG cancel_at = GetTickCount64();
            CHECK(sent, "the long request, a short one behind it and a CANCEL for the long one sent");
            DoneMsg long_done{}, short_done{};
            bool got_long = false, got_short = false;
            ULONGLONG long_at = 0, short_at = 0;
            size_t short_samples = 0;
            while ((!got_long || !got_short) && GetTickCount64() - cancel_at < 30000) {
                Frame f;
                const auto st = client.read(f, 500);
                if (st == PipeStream::ReadStatus::Timeout) continue;
                if (st != PipeStream::ReadStatus::Ok) break;
                if (f.type == MsgType::Audio) {
                    AudioFrame a;
                    if (decode_audio(f.payload, a) && a.request_id == rs.request_id) short_samples += a.pcm.size();
                } else if (f.type == MsgType::Done) {
                    DoneMsg d;
                    if (!decode_done(f.payload, d)) continue;
                    if (d.request_id == rl.request_id) { long_done = d; got_long = true; long_at = GetTickCount64() - cancel_at; }
                    if (d.request_id == rs.request_id) { short_done = d; got_short = true; short_at = GetTickCount64() - cancel_at; }
                }
            }
            std::printf("  after the CANCEL: the long one's DONE (status %u) at %llu ms, the short one's (status %u, %zu samples) at %llu ms\n",
                        long_done.status, long_at, short_done.status, short_samples, short_at);
            CHECK(got_long && long_done.status == kDoneCancelled && long_at <= 150,
                  "the long one's DONE says cancelled within 150 ms of the CANCEL");
            CHECK(got_short && short_done.status == kDoneOk && short_samples > 0 && short_at <= 150 + short_ms + 100,
                  "the short one is done, with audio, within 150 ms plus its own time (and 100 ms) of the CANCEL");
        }
    }

    std::printf("15. a client that leaves ends its synthesis too (on the one-thread host)\n");
    if (single_up && !timed) {
        std::printf("  the long sentence takes under 400 ms here: skipped\n");
        ++g_skipped;
    } else if (timed) {
        HostClient d; std::wstring e;
        const bool up = d.connect(single, 60000, [] { return false; }, e) == HostClient::ConnectResult::Ok;
        CHECK(up, "a second client connected");
        if (up) {
            SynthRequest r; r.request_id = d.next_request_id(); r.text = kLong; r.voice_id = kVoice;
            CHECK(d.send_synth(r), "it asked for the long sentence");
            Sleep(static_cast<DWORD>(long_ms / 3));   // in the middle of its one inference (section 14)
            d.close();
            {
                const ULONGLONG tl = GetTickCount64();
                auto after = synth_and_collect(client, "Hello again.");
                const ULONGLONG ms = GetTickCount64() - tl;
                std::printf("  the first client's \"Hello again.\" done %llu ms after the second client closed\n", ms);
                CHECK(after.got_done && after.done.status == kDoneOk && !after.audio.empty() && ms <= 150 + short_ms + 100,
                      "the first client's next request is done within 150 ms plus its own time (and 100 ms) of the close");
            }
        }
    }

    std::printf("16. the working set at rest (the one-thread host)\n");
    if (single_up) {
        auto big = synth_and_collect(client, kLong, false, 120000);
        auto hello_again = synth_and_collect(client, "Hello again.");
        CHECK(big.got_done && big.done.status == kDoneOk && hello_again.got_done && hello_again.done.status == kDoneOk,
              "the long sentence in full, then \"Hello again.\"");
        PROCESS_MEMORY_COUNTERS pmc{}; pmc.cb = sizeof pmc;
        const bool read = GetProcessMemoryInfo(single_process, &pmc, sizeof pmc) != FALSE;
        std::printf("  working set %.1f MB (peak %.1f MB)\n", pmc.WorkingSetSize / 1048576.0, pmc.PeakWorkingSetSize / 1048576.0);
        CHECK(read && pmc.WorkingSetSize < size_t{kRestLimitMb} << 20, "its working set at rest is below 500 MB (kRestLimitMb)");
        CHECK(client.send_shutdown(), "shutdown sent to it");
        { Frame f; CHECK(client.read(f, 5000) == PipeStream::ReadStatus::Ok && f.type == MsgType::Done, "done after shutdown"); }
        client.close();
        DWORD code = 99;
        CHECK(wait_exit(single_process, 10000, &code) && code == 0, "it exited with 0");
    }
    if (single_process) CloseHandle(single_process);

    std::printf("17. damaged eSpeak NG data: refused with the file's name, and no crash\n");
    { namespace fs = std::filesystem;
      const fs::path dir = fs::temp_directory_path() / (L"kokoro_hosttest_" + std::to_wstring(GetCurrentProcessId()));
      fs::copy(loc.espeak_data, dir, fs::copy_options::recursive);
      const auto garble = [&](const wchar_t* name) {
          const auto size = fs::file_size(dir / name);
          std::ofstream(dir / name, std::ios::binary) << std::string(static_cast<size_t>(size), '\x55');
      };
      HostLocation broken = model_host; broken.espeak_data = dir.wstring(); broken.pipe_override = loc.pipe_override + L".broken";
      garble(L"es_dict");
      { HostClient b; std::wstring e;
        CHECK(b.connect(broken, 60000, [] { return false; }, e) == HostClient::ConnectResult::Ok, "a damaged Spanish dictionary: the host runs");
        const auto es = synth_and_collect(b, "Hola, buenas tardes.", false, 30000, "ef_dora");
        CHECK(es.got_done && es.done.status == kDoneError && es.audio.empty(), "Spanish is refused");
        const auto it = synth_and_collect(b, "Buongiorno.", false, 30000, "if_sara");
        CHECK(it.got_done && it.done.status == kDoneOk && !it.audio.empty(), "Italian still speaks");
        const auto en = synth_and_collect(b, "Hello again.");
        CHECK(en.got_done && en.done.status == kDoneOk && !en.audio.empty(), "English still speaks");
        Frame f; CHECK(b.send_shutdown() && b.read(f, 5000) == PipeStream::ReadStatus::Ok, "shut down"); }
      for (const wchar_t* name : {L"phontab", L"en_dict"}) {
          fs::copy_file(fs::path(loc.espeak_data) / L"phontab", dir / L"phontab", fs::copy_options::overwrite_existing);
          garble(name);
          broken.pipe_override += L"x";
          HostClient b; std::wstring e;
          const auto r = b.connect(broken, 60000, [] { return false; }, e);
          std::printf("  %ls\n", e.c_str());
          CHECK(r == HostClient::ConnectResult::HostFailed && e.find(name) != std::wstring::npos && e.find(L"setup again") != std::wstring::npos,
                "refused: the message names the file and the repair");
      }
      std::error_code ec; fs::remove_all(dir, ec); }

    std::printf("18. shutdown\n");
    CHECK(c.send_shutdown(), "shutdown sent");
    { Frame f; const auto st = c.read(f, 5000); CHECK(st == PipeStream::ReadStatus::Ok && f.type == MsgType::Done, "done after shutdown"); }
    c.close();
    Sleep(1500);
    HANDLE probe = CreateFileW(HostClient::pipe_name(loc).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    CHECK(probe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND, "pipe gone after shutdown");
    if (probe != INVALID_HANDLE_VALUE) CloseHandle(probe);

    if (g_failures) std::printf("HOST TEST FAIL (%d)\n", g_failures);
    else if (g_skipped) std::printf("HOST TEST PASS (%d timing sections skipped: see why above)\n", g_skipped);
    else std::printf("HOST TEST PASS\n");
    return g_failures ? 1 : 0;
}
