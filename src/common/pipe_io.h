#pragma once
#include <windows.h>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include "protocol.h"

namespace kokoro_sapi {

// One end of a named pipe opened with FILE_FLAG_OVERLAPPED (client: CreateFileW; server: CreateNamedPipeW).
// Byte mode. One PipeStream per handle; callers serialize write_frame themselves.
class PipeStream {
public:
    enum class ReadStatus { Ok, Timeout, Closed, Aborted };
    PipeStream() = default;
    explicit PipeStream(HANDLE pipe);                 // takes ownership of the handle
    ~PipeStream();
    PipeStream(const PipeStream&) = delete;
    PipeStream& operator=(const PipeStream&) = delete;
    PipeStream(PipeStream&& other) noexcept;          // steals handle and events, leaves `other` invalid
    PipeStream& operator=(PipeStream&& other) noexcept;   // closes the current handle first
    bool valid() const { return pipe_ != INVALID_HANDLE_VALUE; }
    HANDLE handle() const { return pipe_; }
    // Writes header + payload completely; false when the pipe is gone.
    bool write_frame(proto::MsgType type, const std::vector<uint8_t>& payload);
    // Waits up to timeout_ms (INFINITE allowed) for the first byte of a frame; after that the rest of
    // the frame is read without a timeout. should_abort, when given, is polled every 10 ms during any
    // wait and ends it with Aborted (the pending read is cancelled with CancelIoEx).
    ReadStatus read_frame(proto::Frame& out, DWORD timeout_ms, const std::function<bool()>& should_abort = {});
    void close();
private:
    ReadStatus read_exact(void* buffer, DWORD size, DWORD first_byte_timeout_ms, const std::function<bool()>& should_abort);
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE read_event_ = nullptr;
    HANDLE write_event_ = nullptr;
    // close() may run on another thread while a read or write is in flight (the host closes a connection's
    // stream to wake its reader). It cancels that I/O, then waits for the call to return before closing handles.
    std::shared_mutex use_mutex_;   // shared: read_frame / write_frame; exclusive: closing or replacing the handles
    std::mutex issue_mutex_;        // "check closing_, start the I/O" vs. close()'s "set closing_, cancel the I/O"
    bool closing_ = false;          // guarded by issue_mutex_
};

// Server-side helper: creates one instance of the named pipe (overlapped, byte mode, duplex,
// PIPE_UNLIMITED_INSTANCES); first_instance adds FILE_FLAG_FIRST_PIPE_INSTANCE. The pipe's DACL gives full access to
// SYSTEM, the Administrators and the user `user_sid` names (empty: this process's user, current_user_sid()), and to
// nobody else. Returns INVALID_HANDLE_VALUE and sets *error on failure (ERROR_ACCESS_DENIED with first_instance means
// another server owns the name).
HANDLE create_pipe_instance(const std::wstring& name, bool first_instance, DWORD* error, const std::wstring& user_sid = {});

} // namespace kokoro_sapi
