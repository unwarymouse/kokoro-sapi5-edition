#include "host_client.h"
#include <aclapi.h>
#include <sddl.h>
#include <algorithm>
#include "paths.h"
#include "utf.h"

namespace kokoro_sapi {

namespace {
// One command-line argument in double quotes, escaped the way the CRT and CommandLineToArgvW read it back:
// backslashes are literal except before a quote, so a folder's trailing backslash is doubled.
std::wstring quoted(const std::wstring& arg) {
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') { ++backslashes; continue; }
        out.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        out += c;
        backslashes = 0;
    }
    out.append(backslashes * 2, L'\\');
    return out + L"\"";
}

// The host runs in its own folder, so a relative path is made absolute against the caller's current directory.
std::wstring absolute(const std::wstring& path) {
    if (path.empty()) return path;
    std::wstring out(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetFullPathNameW(path.c_str(), static_cast<DWORD>(out.size()), out.data(), nullptr);
        if (n == 0) return path;
        if (n < out.size()) { out.resize(n); return out; }
        out.resize(n);   // n counts the terminator when the buffer was too small
    }
}

struct OwnedProcess {   // the host this connect() started last, watched until its pipe appears
    HANDLE handle = nullptr;
    ~OwnedProcess() { if (handle) CloseHandle(handle); }
};

bool same_text(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// The path Windows resolves `path` to, without the \\?\ prefix; empty when it cannot be opened. Called on our own
// expected host exe only.
std::wstring final_path(const std::wstring& path) {
    const HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::wstring out(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetFinalPathNameByHandleW(h, out.data(), static_cast<DWORD>(out.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n == 0) { out.clear(); break; }
        if (n < out.size()) { out.resize(n); break; }
        out.resize(n);   // n counts the terminator when the buffer was too small
    }
    CloseHandle(h);
    if (out.rfind(L"\\\\?\\UNC\\", 0) == 0) return L"\\\\" + out.substr(8);
    if (out.rfind(L"\\\\?\\", 0) == 0) return out.substr(4);
    return out;
}

// The process at the server end of a pipe: its id, and its image path (empty when it cannot be opened or named).
struct PipeServer {
    ULONG pid = 0;
    std::wstring image;
};

PipeServer pipe_server(HANDLE pipe) {
    PipeServer who;
    if (!GetNamedPipeServerProcessId(pipe, &who.pid)) return who;
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, who.pid);
    if (!process) return who;
    who.image = process_image(process);
    CloseHandle(process);
    return who;
}

// True when this account, the Administrators (who own what an elevated program creates) or SYSTEM own the pipe. The
// image alone does not say whose host it is: another user can start the real host exe and take it over, as it is their
// own process, and have it answer on this user's pipe name.
bool owned_by_us(HANDLE pipe) {
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr, &sd) != ERROR_SUCCESS)
        return false;
    bool ours = IsWellKnownSid(owner, WinBuiltinAdministratorsSid) || IsWellKnownSid(owner, WinLocalSystemSid);
    LPWSTR sid = nullptr;
    if (!ours && ConvertSidToStringSidW(owner, &sid)) {
        ours = same_text(sid, current_user_sid());
        LocalFree(sid);
    }
    LocalFree(sd);
    return ours;
}

// Who answered on the voice's pipe, checked before anything is sent: the host, a host that left meanwhile (an idle exit
// racing this connect: its end of the pipe is closed), or another program that took the name first. That one gets no
// HELLO and no text, and cannot act as this client either (the pipe is opened for identification only).
enum class Answer { Host, Gone, Other };
Answer who_answered(HANDLE pipe, const std::wstring& host_exe, PipeServer& server) {
    server = pipe_server(pipe);
    if (is_image_of(server.image, host_exe) && owned_by_us(pipe)) return Answer::Host;
    DWORD available = 0;
    if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
        const DWORD err = GetLastError();
        if (err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED) return Answer::Gone;
    }
    return Answer::Other;
}

// A host that exits 0 found the pipe name taken. If no pipe shows up this long after that exit, the owner left
// too (an idle exit racing this connect) and connect() starts one more host.
constexpr ULONGLONG kRespawnAfterMs = 500;

// A host that dies (a crash, a kill) closes its pipe handles one by one: a client that lost it mid-synthesis and
// connects again at once can still open another instance, and then finds it closed or cannot name its process any more.
// So many times in one connect that is tried again, after a moment each.
constexpr int kDyingHostRetries = 3;
constexpr DWORD kDyingHostRetryMs = 50;
} // namespace

std::wstring process_image(HANDLE process) {
    std::wstring image(MAX_PATH, L'\0');
    for (;;) {
        DWORD size = static_cast<DWORD>(image.size());
        if (QueryFullProcessImageNameW(process, 0, image.data(), &size)) {
            image.resize(size);
            return image;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || image.size() >= 32768) return {};
        image.resize(image.size() * 2);
    }
}

bool is_image_of(const std::wstring& image, const std::wstring& expected_exe) {
    if (image.empty() || expected_exe.empty() || image.rfind(L"\\\\", 0) == 0) return false;
    const std::wstring reported = absolute(image);   // GetFullPathNameW: a string operation, no file system access
    if (reported.rfind(L"\\\\", 0) == 0) return false;   // "//server/share/..." comes out as \\server\share\...
    const std::wstring wanted = absolute(expected_exe);
    if (same_text(reported, wanted)) return true;
    const std::wstring resolved = final_path(wanted);   // our file, never the reported one
    return !resolved.empty() && same_text(resolved, reported);
}

std::wstring HostClient::pipe_name(const HostLocation& where) {
    return where.pipe_override.empty() ? host_pipe_name() : where.pipe_override;
}

bool HostClient::spawn_host(const HostLocation& where, HANDLE* process, std::wstring& error) {
    if (process) *process = nullptr;
    const std::wstring exe = absolute(where.host_exe);
    std::wstring cmdline = L"\"" + exe + L"\" --model-dir " + quoted(absolute(where.model_dir)) + L" --espeak-data " +
                           quoted(absolute(where.espeak_data));
    if (!where.pipe_override.empty()) cmdline += L" --pipe " + quoted(where.pipe_override);
    if (where.idle_seconds > 0) cmdline += L" --idle-seconds " + std::to_wstring(where.idle_seconds);
    if (where.threads > 0) cmdline += L" --threads " + std::to_wstring(where.threads);
    if (!where.backend.empty()) cmdline += L" --backend " + quoted(where.backend);
    const std::wstring dir = parent_directory(exe);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    auto start = [&](DWORD flags) {
        return CreateProcessW(exe.c_str(), cmdline.data(), nullptr, nullptr, FALSE, flags, nullptr,
                              dir.empty() ? nullptr : dir.c_str(), &si, &pi) != FALSE;
    };
    // Breakaway keeps the host alive when the client's job object is closed; a job may forbid it.
    bool ok = start(CREATE_NO_WINDOW | CREATE_BREAKAWAY_FROM_JOB);
    if (!ok && GetLastError() == ERROR_ACCESS_DENIED) ok = start(CREATE_NO_WINDOW);
    if (!ok) {
        error = L"cannot start KokoroSapiHost.exe (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    CloseHandle(pi.hThread);
    if (process) *process = pi.hProcess;
    else CloseHandle(pi.hProcess);
    return true;
}

HostClient::ConnectResult HostClient::connect(const HostLocation& where, DWORD timeout_ms,
                                              const std::function<bool()>& should_abort, std::wstring& error) {
    close();
    const std::wstring name = pipe_name(where);
    if (name.empty()) {   // host_pipe_name: this process's user SID could not be read
        error = L"cannot determine the current user";
        return ConnectResult::HostFailed;
    }
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    OwnedProcess spawned;
    int spawns = 0;              // hosts this call started: the first, and at most one more after a 0 exit
    ULONGLONG respawn_at = 0;    // when that one more host is due (0: none planned)
    int dying_retries = 0;       // kDyingHostRetries
    for (;;) {
        HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            PipeServer server;
            const Answer answer = who_answered(h, where.host_exe, server);
            if (answer == Answer::Other) {
                CloseHandle(h);
                if (server.image.empty() && dying_retries++ < kDyingHostRetries) {
                    Sleep(kDyingHostRetryMs);
                    if (should_abort && should_abort()) return ConnectResult::Aborted;
                    continue;
                }
                // The engine logs this message (sapi.log); the settings window shows it.
                error = L"another program answered on the voice pipe (process " + std::to_wstring(server.pid) + L", " +
                        (server.image.empty() ? std::wstring(L"image unknown") : server.image) + L")";
                return ConnectResult::HostFailed;
            }
            pipe_ = PipeStream(h);
            // A host that left, or a HELLO that cannot be written, means the host closed its end (an idle exit
            // racing this connect): retried below like a close during the handshake.
            if (answer == Answer::Host && pipe_.write_frame(proto::MsgType::Hello, proto::encode_hello())) {
                for (;;) {
                    proto::Frame f;
                    const DWORD left = static_cast<DWORD>(std::max<LONGLONG>(0, static_cast<LONGLONG>(deadline - GetTickCount64())));
                    const auto st = pipe_.read_frame(f, left, should_abort);
                    if (st == PipeStream::ReadStatus::Aborted) { close(); return ConnectResult::Aborted; }
                    if (st == PipeStream::ReadStatus::Timeout) { close(); error = L"the voice host took too long to load"; return ConnectResult::Timeout; }
                    if (st == PipeStream::ReadStatus::Closed) break;      // host went away during the handshake: retry below
                    if (f.type == proto::MsgType::HelloOk) {
                        if (!proto::decode_hello_ok(f.payload, info_)) { close(); error = L"the voice host sent a malformed HELLO_OK"; return ConnectResult::HostFailed; }
                        // A host of another release (an update replaced the files while an old host still runs)
                        // would read these frames differently.
                        if (info_.protocol_version != proto::kProtocolVersion || info_.sample_rate != proto::kOutputSampleRate) {
                            close();
                            error = L"the voice host speaks protocol " + std::to_wstring(info_.protocol_version) +
                                    L", this program " + std::to_wstring(proto::kProtocolVersion);
                            return ConnectResult::HostFailed;
                        }
                        return ConnectResult::Ok;
                    }
                    if (f.type == proto::MsgType::Error) {
                        proto::ErrorMsg e;
                        proto::decode_error(f.payload, e);
                        error = to_utf16(e.message);
                        close();
                        return ConnectResult::HostFailed;
                    }
                }
            }
            close();
            if (dying_retries++ >= kDyingHostRetries) { error = L"the voice host closed the connection"; return ConnectResult::HostFailed; }
            Sleep(kDyingHostRetryMs);
        } else {
            const DWORD err = GetLastError();
            if (err == ERROR_PIPE_BUSY) {
                WaitNamedPipeW(name.c_str(), 50);
            } else if (err == ERROR_FILE_NOT_FOUND) {
                if (spawns == 0 || (respawn_at != 0 && GetTickCount64() >= respawn_at)) {
                    if (!spawn_host(where, &spawned.handle, error)) return ConnectResult::HostFailed;
                    ++spawns;
                    respawn_at = 0;
                } else if (spawned.handle && WaitForSingleObject(spawned.handle, 0) == WAIT_OBJECT_0) {
                    // Our host is gone and no pipe is there. A non-zero code is a failure: report it now. Code 0
                    // means another host owned the pipe name; it may still be starting, or it may have been
                    // leaving (an idle exit), and then no pipe comes back: plan one more host (kRespawnAfterMs).
                    DWORD code = 0;
                    GetExitCodeProcess(spawned.handle, &code);
                    if (code != 0) {
                        error = L"KokoroSapiHost.exe exited with code " + std::to_wstring(code) + L" before it answered";
                        return ConnectResult::HostFailed;
                    }
                    CloseHandle(spawned.handle);
                    spawned.handle = nullptr;
                    if (spawns == 1) respawn_at = GetTickCount64() + kRespawnAfterMs;
                }
                Sleep(50);
            } else {
                error = L"cannot open the voice pipe (error " + std::to_wstring(err) + L")";
                return ConnectResult::HostFailed;
            }
        }
        if (should_abort && should_abort()) return ConnectResult::Aborted;
        if (GetTickCount64() >= deadline) { error = L"the voice host did not start in time"; return ConnectResult::Timeout; }
    }
}

bool HostClient::send_synth(const proto::SynthRequest& req) { return pipe_.write_frame(proto::MsgType::Synth, proto::encode_synth(req)); }
bool HostClient::send_cancel(uint32_t request_id) { return pipe_.write_frame(proto::MsgType::Cancel, proto::encode_cancel(request_id)); }
bool HostClient::send_shutdown() { return pipe_.write_frame(proto::MsgType::Shutdown, {}); }
bool HostClient::send_ping() { return pipe_.write_frame(proto::MsgType::Ping, {}); }

PipeStream::ReadStatus HostClient::read(proto::Frame& out, DWORD timeout_ms, const std::function<bool()>& should_abort) {
    return pipe_.read_frame(out, timeout_ms, should_abort);
}

void HostClient::close() {
    pipe_.close();
    info_ = proto::HelloOk{};
}

} // namespace kokoro_sapi
