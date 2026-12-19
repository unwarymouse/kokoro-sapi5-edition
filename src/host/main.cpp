// KokoroSapiHost.exe: loads the Kokoro model once and serves every voice of its catalogue over one named pipe per
// user and session (server.h), or stops running hosts.
#include <windows.h>
#include <wtsapi32.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include "espeak_files.h"
#include "host_client.h"
#include "logger.h"
#include "paths.h"
#include "pipe_io.h"
#include "server.h"
#include "settings.h"
#include "synth_backend.h"
#include "synth_tuning.h"
#include "version.h"

using namespace kokoro_sapi;

namespace {

constexpr int kExitOk = 0;
constexpr int kExitLoadFailed = 2;
constexpr int kExitBadArguments = 3;

// --shutdown and --shutdown-all bound every step: Setup and the uninstaller wait for this process, elevated, and must
// never hang on whatever holds a pipe name.
constexpr DWORD kOpenMs = 3000;       // a busy pipe is tried again until then (one budget for all the pipes)
constexpr DWORD kExchangeMs = 3000;   // per host: its SHUTDOWN written and its DONE read
constexpr DWORD kExitWaitMs = 5000;   // then the hosts that said DONE get this long, all together, to exit

const wchar_t kUsage[] =
    L"usage:\n"
    L"  KokoroSapiHost.exe --model-dir <dir> --espeak-data <dir> [--idle-seconds N] [--pipe <name>]\n"
    L"                    [--threads N]   (1..64 synthesis threads; default: the Threads setting, else automatic)\n"
    L"                    [--backend kokoro|stub]   (stub: silence, for tests; default kokoro)\n"
    L"  KokoroSapiHost.exe --check-voice <folder>   (0: the added voice in it can speak; else the reason on stderr)\n"
    L"  KokoroSapiHost.exe --shutdown [--pipe <name>]   (default: this user's host in this session)\n"
    L"  KokoroSapiHost.exe --shutdown-all\n";

struct Args {
    std::wstring model_dir, espeak_data, pipe, check_voice;
    int idle_seconds = 600;
    int threads = 0;   // --threads N, 1..kMaxSynthThreads; 0 = not given
    bool stub = false; // --backend stub: phase 1's silence (synth_backend.h), for the fast deterministic tests
    bool shutdown = false, shutdown_all = false;
};

bool parse_args(int argc, wchar_t** argv, Args& a) {
    for (int i = 1; i < argc; ++i) {
        const std::wstring option = argv[i];
        if (option == L"--shutdown") { a.shutdown = true; continue; }
        if (option == L"--shutdown-all") { a.shutdown_all = true; continue; }
        if (i + 1 >= argc) return false;
        const std::wstring value = argv[++i];
        if (option == L"--model-dir") a.model_dir = value;
        else if (option == L"--espeak-data") a.espeak_data = value;
        else if (option == L"--pipe") a.pipe = value;
        else if (option == L"--check-voice") a.check_voice = value;
        else if (option == L"--backend") {
            if (value != L"stub" && value != L"kokoro") return false;
            a.stub = value == L"stub";
        }
        else if (option == L"--idle-seconds") {
            wchar_t* end = nullptr;
            const long n = std::wcstol(value.c_str(), &end, 10);
            if (value.empty() || *end != L'\0' || n < 1) return false;
            a.idle_seconds = static_cast<int>(n);
        } else if (option == L"--threads") {
            wchar_t* end = nullptr;
            const long n = std::wcstol(value.c_str(), &end, 10);
            if (value.empty() || *end != L'\0' || n < 1 || n > kMaxSynthThreads) return false;
            a.threads = static_cast<int>(n);
        } else {
            return false;
        }
    }
    return true;
}

// This exe's own path: only a server that runs this same file is told to exit.
std::wstring own_exe_path() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (n == 0) return {};
        if (n < path.size()) { path.resize(n); return path; }
        if (path.size() >= 32768) return {};
        path.resize(path.size() * 2);
    }
}

// Opens `pipe_name` for identification only: whatever holds the name cannot act as Setup, which runs this elevated.
// A busy pipe (a host between two pipe instances) is tried again until `deadline`; every pipe gets one try.
HANDLE open_pipe(const std::wstring& pipe_name, ULONGLONG deadline) {
    for (;;) {
        const HANDLE h = CreateFileW(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                     FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_PIPE_BUSY) return h;
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) return INVALID_HANDLE_VALUE;
        // At least 1 ms: 0 would be NMPWAIT_USE_DEFAULT_WAIT, the time-out the pipe's creator chose.
        WaitNamedPipeW(pipe_name.c_str(), static_cast<DWORD>(std::min<ULONGLONG>(deadline - now, 100)));
    }
}

// SHUTDOWN on `pipe`, the write given up at `deadline`.
bool write_shutdown(HANDLE pipe, ULONGLONG deadline) {
    uint8_t frame[proto::kHeaderSize];
    proto::put_header(frame, proto::MsgType::Shutdown, 0);
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return false;
    bool ok = WriteFile(pipe, frame, static_cast<DWORD>(sizeof frame), nullptr, &ov) || GetLastError() == ERROR_IO_PENDING;
    if (ok) {
        const ULONGLONG now = GetTickCount64();
        if (WaitForSingleObject(ov.hEvent, now >= deadline ? 0 : static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0)
            CancelIoEx(pipe, &ov);
        DWORD written = 0;
        ok = GetOverlappedResult(pipe, &ov, &written, TRUE) && written == sizeof frame;   // returns once cancelled
    }
    CloseHandle(ov.hEvent);
    return ok;
}

// SHUTDOWN to the host on `pipe_name`, if one listens and its process runs `own_exe`: anything else that holds the name
// gets no byte. Returns that host's process (SYNCHRONIZE) when it answered DONE, for the caller to wait on and close.
// Each step is bounded: the open by `open_deadline`, SHUTDOWN and DONE by kExchangeMs. Never starts a host.
HANDLE stop_host_on(const std::wstring& pipe_name, const std::wstring& own_exe, ULONGLONG open_deadline) {
    const HANDLE h = open_pipe(pipe_name, open_deadline);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    // The server's process, opened once before anything is sent: the image checked is the process waited on, and its id
    // cannot name another process meanwhile. Without query rights the image stays unknown and nothing is sent.
    ULONG pid = 0;
    HANDLE process = GetNamedPipeServerProcessId(h, &pid)
                         ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid) : nullptr;
    const std::wstring image = process ? process_image(process) : std::wstring();
    if (!is_image_of(image, own_exe)) {
        CloseHandle(h);
        if (process) CloseHandle(process);
        std::fwprintf(stderr, L"left alone: %ls (process %lu, %ls, is not this KokoroSapiHost.exe)\n", pipe_name.c_str(), pid,
                      image.empty() ? L"image unknown" : image.c_str());
        return nullptr;
    }
    bool done = false;
    {
        PipeStream s(h);
        const ULONGLONG deadline = GetTickCount64() + kExchangeMs;
        proto::Frame f;
        done = write_shutdown(s.handle(), deadline) &&
               s.read_frame(f, kExchangeMs, [deadline] { return GetTickCount64() >= deadline; }) == PipeStream::ReadStatus::Ok &&
               f.type == proto::MsgType::Done;
    }   // this end of the pipe is closed before the wait
    if (!done) {
        CloseHandle(process);
        return nullptr;
    }
    return process;
}

// Up to kExitWaitMs, all together, for the hosts told to exit, so that the files they held (their exe, the runtime DLLs,
// the model) can be replaced or deleted once this returns (Setup, the uninstaller and the Settings window rely on that).
void wait_for_exits(const std::vector<HANDLE>& processes) {
    const ULONGLONG deadline = GetTickCount64() + kExitWaitMs;
    for (const HANDLE process : processes) {
        const ULONGLONG now = GetTickCount64();
        WaitForSingleObject(process, now >= deadline ? 0 : static_cast<DWORD>(deadline - now));
        CloseHandle(process);
    }
}

// True for a host's pipe name, KokoroTTS.SAPI.<session-id>.<user-sid> with nothing after it (paths.h host_pipe_name).
bool is_host_pipe(const std::wstring& name) {
    const size_t prefix = std::size(kPipePrefix) - 1;
    if (name.size() <= prefix || _wcsnicmp(name.c_str(), kPipePrefix, prefix) != 0) return false;
    size_t i = prefix;
    while (i < name.size() && std::iswdigit(name[i])) ++i;   // the session id
    if (i == prefix || i >= name.size() || name[i] != L'.') return false;
    const size_t sid = ++i;
    while (i < name.size() && (name[i] == L'S' || name[i] == L'-' || std::iswdigit(name[i]))) ++i;   // the user's SID
    return i > sid + 2 && i == name.size() && name.compare(sid, 2, L"S-") == 0;
}

// Setup runs elevated, but Windows still refuses an administrator another user's process (its image cannot be read, and
// stop_host_on leaves it alone) until the debug privilege they hold is switched on. Without it (not elevated): no change.
void enable_debug_privilege() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token)) return;
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &tp.Privileges[0].Luid))
        AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr);
    CloseHandle(token);
}

// Every running host, whichever account started it and in whichever session: the pipes named like a host's whose
// server runs this exe. Setup and the uninstaller run elevated and the pipes admit the Administrators, so the hosts of
// other accounts (SYSTEM's, for NVDA on the secure desktop) stop as well. However many pipes match, the opens share one
// kOpenMs budget and the exits one kExitWaitMs wait.
void shutdown_all() {
    enable_debug_privilege();
    std::vector<std::wstring> pipes;   // all found first: every shutdown changes the list of pipes
    WIN32_FIND_DATAW found{};
    const HANDLE find = FindFirstFileW(L"\\\\.\\pipe\\*", &found);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        if (is_host_pipe(found.cFileName)) pipes.push_back(std::wstring(L"\\\\.\\pipe\\") + found.cFileName);
    } while (FindNextFileW(find, &found));
    FindClose(find);
    const std::wstring own_exe = own_exe_path();
    const ULONGLONG open_deadline = GetTickCount64() + kOpenMs;
    std::vector<HANDLE> stopping;
    for (const std::wstring& pipe : pipes) {
        if (const HANDLE process = stop_host_on(pipe, own_exe, open_deadline)) stopping.push_back(process);
    }
    wait_for_exits(stopping);
}

// --shutdown: the one host on `pipe_name`, as above.
void shutdown_one(const std::wstring& pipe_name) {
    std::vector<HANDLE> stopping;
    if (const HANDLE process = stop_host_on(pipe_name, own_exe_path(), GetTickCount64() + kOpenMs)) stopping.push_back(process);
    wait_for_exits(stopping);
}

// True when the voice token names another folder's host: Kokoro TTS was reinstalled elsewhere (or a development build
// answered for it) while a program that still had the old engine loaded kept this host, or started it again. The
// installed engine refuses this host ("another program answered on the voice pipe"), so it must not idle on the user's
// pipe for ten minutes. No token (uninstalled, or never registered): no other host is wanted, false.
bool another_install_took_over() {
    const std::optional<MachineSettings> machine = load_machine_settings();
    if (!machine) return false;
    return !is_image_of(process_image(GetCurrentProcess()), join_path(join_path(machine->install_dir, L"bin"), L"KokoroSapiHost.exe"));
}

// A message on the user's screen: the programs that speak show no reason when a voice fails. Windows itself shows it
// (WTSSendMessage), so this host can exit and Setup replace it meanwhile. Once per sign-in, which a volatile key
// remembers: each Speak may start another host that finds the same file. Not for SYSTEM's host (the sign-in screen).
void warn_of_damaged_file(const std::wstring& path) {
    global_log().log("damaged or missing: %ls", path.c_str());
    if (current_user_sid() == L"S-1-5-18") return;
    // While Setup copies (KokoroTTS.iss, SetupMutex) the files are of two versions for a moment: nothing is damaged.
    const HANDLE setup = OpenMutexW(SYNCHRONIZE, FALSE, L"Global\\KokoroTTS.SAPI.Setup");
    const bool setup_runs = setup || GetLastError() == ERROR_ACCESS_DENIED;
    if (setup) CloseHandle(setup);
    if (setup_runs) {
        global_log().log("Setup is running: no warning");
        return;
    }
    const std::wstring key_name = std::wstring(kUserSettingsKey) + L"\\DamageWarned";
    HKEY key = nullptr;
    DWORD disposition = 0;
    // The settings' key first, as a lasting one: the call below would make it volatile too, and the settings saved in it.
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUserSettingsKey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_QUERY_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    RegCloseKey(key);
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key_name.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_QUERY_VALUE, nullptr, &key, &disposition) != ERROR_SUCCESS)
        return;
    RegCloseKey(key);
    if (disposition != REG_CREATED_NEW_KEY) return;
    std::wstring title = L"Kokoro TTS";
    std::wstring text = L"Kokoro TTS cannot speak, or not in every language, because one of its files is damaged or missing:\n\n" +
                        path + L"\n\nRun the Kokoro TTS setup again to repair it. Your settings are kept.";
    DWORD response = 0;
    if (!WTSSendMessageW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, title.data(), static_cast<DWORD>(title.size() * sizeof(wchar_t)),
                         text.data(), static_cast<DWORD>(text.size() * sizeof(wchar_t)), MB_OK | MB_ICONWARNING, 0, &response, FALSE))
        global_log().log("the warning could not be shown (error %lu)", GetLastError());
}

// --check-voice: the settings window asks before it adds a voice. The reason goes to stderr as UTF-8 (it may name a path).
int check_voice(const std::wstring& folder) {
    const SynthThreads threads = choose_synth_threads(0, load_user_settings().threads, performance_core_count(), logical_processor_count());
    std::string error;
    if (host::check_added_voice(folder, synth_tuning(threads.count), error)) return kExitOk;
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), error.data(), static_cast<DWORD>(error.size()), &written, nullptr);
    return kExitLoadFailed;
}

// Windows gives a new process the processors its parent may run on, and its priority class when that is idle or below
// normal. The program that happens to start the host is only its first client: one held to a single processor (an old
// game, `start /affinity`) or running in the background must not slow down the speech of every program after it.
void leave_parents_limits() {
    DWORD_PTR allowed = 0, all = 0;   // both stay 0 when the threads span processor groups: nothing to widen then
    if (GetProcessAffinityMask(GetCurrentProcess(), &allowed, &all) && allowed != all)
        SetProcessAffinityMask(GetCurrentProcess(), all);   // fails in a job that sets the processors itself: they stay
    const DWORD priority = GetPriorityClass(GetCurrentProcess());
    if (priority == IDLE_PRIORITY_CLASS || priority == BELOW_NORMAL_PRIORITY_CLASS)
        SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);
}

int serve(const Args& a) {
    leave_parents_limits();   // before the threads are created and the priority is raised below
    Logger& log = global_log();
    log.open(join_path(log_dir(), L"host.log"));
    // The threads first: the priority depends on them.
    const int cores = performance_core_count(), logical = logical_processor_count();
    const SynthThreads threads = choose_synth_threads(a.threads, load_user_settings().threads, cores, logical);
    // Speech is what the user waits on: under load (a build, a game) above-normal priority keeps it from queueing
    // behind normal work (research note 2026-11-08, section 4); idle, it changes nothing. Not when the threads fill
    // every logical processor: above the screen reader's priority they would let nothing else run during an inference.
    // With kHostAboveNormalPriority off the log line must not blame the threads, so that case has its own wording.
    HostPriority priority = kHostAboveNormalPriority ? HostPriority::normal_every_processor : HostPriority::normal_by_choice;
    DWORD raise_error = 0;
    if (host_runs_above_normal(threads.count, logical)) {
        priority = HostPriority::above_normal;
        if (!SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS)) {
            raise_error = GetLastError();
            priority = HostPriority::normal_not_raised;
        }
    }
    host::ServerOptions opts{a.pipe.empty() ? host_pipe_name() : a.pipe, a.idle_seconds, nullptr};
    if (a.pipe.empty()) {   // a test's private pipe is in nobody's way, and its damaged files are no news to the user
        opts.superseded = another_install_took_over;
        host::on_espeak_file_damaged(warn_of_damaged_file);
    }
    if (opts.pipe_name.empty()) {   // host_pipe_name: the process token's user SID could not be read
        log.log("not serving: cannot determine the current user (its SID is part of the pipe name)");
        return kExitBadArguments;
    }
    const std::unique_ptr<host::ISynthBackend> synth = a.stub ? host::make_stub_backend() : host::make_kokoro_backend();
    host::Server server(opts, *synth, log);
    std::wstring error;
    if (!server.listen(error)) {
        const DWORD code = GetLastError();   // listen() leaves the pipe error there
        log.log("not serving on %ls: %ls", opts.pipe_name.c_str(), error.c_str());
        return code == ERROR_ACCESS_DENIED ? kExitOk : kExitBadArguments;
    }
    log.log("host %s serving on %ls (backend %s, idle exit after %d s)", KOKORO_SAPI_VERSION_STRING,
            opts.pipe_name.c_str(), synth->name(), a.idle_seconds);
    log.log("synthesis threads: %d (%s; %d performance cores, %d logical processors)", threads.count, threads.source,
            cores, logical);
    const SynthTuning tuning = synth_tuning(threads.count);
    log.log("%s", describe_session(tuning, priority, raise_error).c_str());
    // The user's voice, so that an added one's model is the first (a test's private host does not read the user's settings).
    const std::wstring first_voice = a.pipe.empty() ? load_user_settings().active_voice : std::wstring();
    std::atomic<bool> load_ok{false}, run_finished{false};
    std::thread loader([&] {
        const ULONGLONG t0 = GetTickCount64();
        std::string load_error;
        const bool ok = synth->load(host::BackendPaths{a.model_dir, a.espeak_data, first_voice}, tuning, load_error);
        if (ok) log.log("backend loaded in %llu ms: %s, from %ls", GetTickCount64() - t0, synth->name(), a.model_dir.c_str());
        else log.log("the %s backend failed to load: %s", synth->name(), load_error.c_str());
        load_ok = ok;
        server.set_ready(ok, load_error);
        if (!ok) {   // 3 s lets clients waiting in HELLO receive the ERROR; a SHUTDOWN meanwhile ends it sooner
            const ULONGLONG until = GetTickCount64() + 3000;
            while (!run_finished && GetTickCount64() < until) Sleep(50);
            server.request_shutdown();
        }
    });
    const int rc = server.run();
    run_finished = true;
    loader.join();
    log.log("host exiting");
    return load_ok ? rc : kExitLoadFailed;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    // First, before anything loads a DLL: no system error dialog may hold a hidden host open.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const auto usage = [] { std::fputws(kUsage, stderr); return kExitBadArguments; };
    Args a;
    if (!parse_args(argc, argv, a)) return usage();
    if (a.shutdown_all) {
        shutdown_all();
        return kExitOk;
    }
    if (a.shutdown) {
        const std::wstring pipe = a.pipe.empty() ? host_pipe_name() : a.pipe;
        if (pipe.empty()) {
            std::fputws(L"cannot determine the current user (its SID is part of the pipe name)\n", stderr);
            return kExitBadArguments;
        }
        shutdown_one(pipe);
        return kExitOk;
    }
    if (!a.check_voice.empty()) return check_voice(a.check_voice);
    if (a.model_dir.empty() || a.espeak_data.empty()) return usage();
    return serve(a);
}
