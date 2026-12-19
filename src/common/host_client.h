#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include "pipe_io.h"
#include "protocol.h"

namespace kokoro_sapi {

// How long a connect waits for the host's HELLO_OK: a host's first start includes its model load (slow disks,
// antivirus scans). The engine's Speak and the settings window's voice check wait the same.
constexpr DWORD kHostConnectTimeoutMs = 30000;

// The image path Windows reports for `process` (QueryFullProcessImageNameW; the handle needs
// PROCESS_QUERY_LIMITED_INFORMATION); empty when it cannot be read.
std::wstring process_image(HANDLE process);
// True when `image`, a path Windows reported for a process, names `expected_exe`: the same path, case-insensitively,
// once both went through GetFullPathNameW (a string operation), or the final path of `expected_exe` (8.3 names,
// junctions and subst drives resolved; GetFinalPathNameByHandleW). Only `expected_exe` is ever opened, never `image`:
// the process at the other end of a pipe chooses its own image, and opening a path on another machine would make this
// process log on there with its user's credentials. An `image` that starts with \\ never matches (Kokoro TTS installs
// on a local drive).
bool is_image_of(const std::wstring& image, const std::wstring& expected_exe);

struct HostLocation {
    std::wstring host_exe;        // ...\bin\KokoroSapiHost.exe
    std::wstring model_dir;       // <install>\model: the model, voices\<id>.bin and voices.json
    std::wstring espeak_data;     // ...\espeak-ng-data
    std::wstring pipe_override;   // tests only: use this pipe name instead of host_pipe_name()
    int idle_seconds = 0;         // tests only: passed as --idle-seconds when > 0
    int threads = 0;              // tests only: passed as --threads when > 0
    std::wstring backend;         // tests only: passed as --backend when not empty ("stub": silence, no model)
};

// A connection to the host process, which serves every voice (each SYNTH names one). Not thread-safe; one per engine
// instance.
class HostClient {
public:
    enum class ConnectResult { Ok, Aborted, Timeout, HostFailed };
    // Connects to the host's pipe, starting KokoroSapiHost.exe when nothing listens, then performs the
    // HELLO handshake; a host whose HELLO_OK has another protocol version or sample rate fails (HostFailed). The reads (the HELLO_OK) poll should_abort every 10 ms; connect itself checks it between steps of
    // 50 ms while the host starts or the pipe is busy. HostFailed carries the host's message in `error`. The
    // process at the other end must run where.host_exe (is_image_of) and its pipe belong to this user, the
    // Administrators or SYSTEM; anything else gets no HELLO and the connect fails
    // with "another program answered on the voice pipe (process <id>, <image>)". A process
    // that cannot be named, or that closes the pipe during the handshake, may be a host that is just dying: tried again
    // up to three times, 50 ms apart. The pipe is opened for identification
    // only (SECURITY_SQOS_PRESENT). Without this process's user SID there is no pipe name: HostFailed, "cannot determine
    // the current user".
    ConnectResult connect(const HostLocation& where, DWORD timeout_ms, const std::function<bool()>& should_abort, std::wstring& error);
    bool connected() const { return pipe_.valid(); }
    const proto::HelloOk& info() const { return info_; }
    bool send_synth(const proto::SynthRequest& req);
    bool send_cancel(uint32_t request_id);
    bool send_shutdown();
    bool send_ping();
    PipeStream::ReadStatus read(proto::Frame& out, DWORD timeout_ms, const std::function<bool()>& should_abort = {});
    void close();
    uint32_t next_request_id() { return ++last_id_; }
    static std::wstring pipe_name(const HostLocation& where);
    // CreateProcess of the host (no window; CREATE_BREAKAWAY_FROM_JOB when allowed). The returned process
    // handle is the caller's to close (nullptr when not wanted).
    static bool spawn_host(const HostLocation& where, HANDLE* process, std::wstring& error);
private:
    PipeStream pipe_;
    proto::HelloOk info_;
    uint32_t last_id_ = 0;
};

} // namespace kokoro_sapi
