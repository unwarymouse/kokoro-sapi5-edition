#include "pipe_io.h"
#include <sddl.h>
#include <algorithm>
#include <cstring>
#include <utility>
#include "paths.h"

namespace kokoro_sapi {

namespace {
constexpr DWORD kPollMs = 10;   // how often a waiting read asks should_abort: an abort during the
                                // wait for a piece ends the Speak within this (50 until 1.4)
}

PipeStream::PipeStream(HANDLE pipe) {
    if (pipe == nullptr || pipe == INVALID_HANDLE_VALUE) return;
    pipe_ = pipe;
    read_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    write_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!read_event_ || !write_event_) close();   // unusable without both events: release everything it owns
}

PipeStream::~PipeStream() { close(); }

PipeStream::PipeStream(PipeStream&& other) noexcept
    : pipe_(std::exchange(other.pipe_, INVALID_HANDLE_VALUE)),
      read_event_(std::exchange(other.read_event_, nullptr)),
      write_event_(std::exchange(other.write_event_, nullptr)) {}

PipeStream& PipeStream::operator=(PipeStream&& other) noexcept {
    if (this != &other) {
        close();
        std::unique_lock use_guard(use_mutex_);
        std::lock_guard issue_guard(issue_mutex_);
        pipe_ = std::exchange(other.pipe_, INVALID_HANDLE_VALUE);
        read_event_ = std::exchange(other.read_event_, nullptr);
        write_event_ = std::exchange(other.write_event_, nullptr);
        closing_ = false;
    }
    return *this;
}

void PipeStream::close() {
    {
        std::lock_guard cancel_guard(issue_mutex_);
        closing_ = true;                                                  // no read or write starts after this
        if (pipe_ != INVALID_HANDLE_VALUE) CancelIoEx(pipe_, nullptr);    // wakes one waiting on another thread
    }
    std::unique_lock use_guard(use_mutex_);                               // and waits until that call has returned
    std::lock_guard issue_guard(issue_mutex_);
    if (pipe_ != INVALID_HANDLE_VALUE) { CloseHandle(pipe_); pipe_ = INVALID_HANDLE_VALUE; }
    if (read_event_) { CloseHandle(read_event_); read_event_ = nullptr; }
    if (write_event_) { CloseHandle(write_event_); write_event_ = nullptr; }
}

bool PipeStream::write_frame(proto::MsgType type, const std::vector<uint8_t>& payload) {
    if (payload.size() > proto::kMaxPayload) return false;   // the reader would reject the header
    // One buffer, one WriteFile: once a reader sees a frame's first byte, the whole frame is already queued.
    std::vector<uint8_t> frame(proto::kHeaderSize + payload.size());
    proto::put_header(frame.data(), type, static_cast<uint32_t>(payload.size()));
    if (!payload.empty()) std::memcpy(frame.data() + proto::kHeaderSize, payload.data(), payload.size());
    std::shared_lock use_guard(use_mutex_);
    const DWORD total = static_cast<DWORD>(frame.size());
    DWORD sent = 0;
    while (sent < total) {
        OVERLAPPED ov{};
        ov.hEvent = write_event_;
        {
            std::lock_guard issue_guard(issue_mutex_);
            if (closing_ || pipe_ == INVALID_HANDLE_VALUE) return false;
            ResetEvent(write_event_);
            if (!WriteFile(pipe_, frame.data() + sent, total - sent, nullptr, &ov) && GetLastError() != ERROR_IO_PENDING)
                return false;
        }
        DWORD n = 0;
        if (!GetOverlappedResult(pipe_, &ov, &n, TRUE) || n == 0) return false;
        sent += n;
    }
    return true;
}

PipeStream::ReadStatus PipeStream::read_frame(proto::Frame& out, DWORD timeout_ms, const std::function<bool()>& should_abort) {
    std::shared_lock use_guard(use_mutex_);
    uint8_t header[proto::kHeaderSize];
    ReadStatus st = read_exact(header, static_cast<DWORD>(proto::kHeaderSize), timeout_ms, should_abort);
    if (st != ReadStatus::Ok) return st;
    uint32_t length = 0;
    if (!proto::parse_header(header, out.type, length)) return ReadStatus::Closed;   // a corrupt header: the stream is unusable
    out.payload.resize(length);
    if (length) st = read_exact(out.payload.data(), length, INFINITE, should_abort);
    return st;
}

PipeStream::ReadStatus PipeStream::read_exact(void* buffer, DWORD size, DWORD first_byte_timeout_ms,
                                              const std::function<bool()>& should_abort) {
    auto* const bytes = static_cast<uint8_t*>(buffer);
    const ULONGLONG start = GetTickCount64();
    DWORD got = 0;
    while (got < size) {
        OVERLAPPED ov{};
        ov.hEvent = read_event_;
        {
            std::lock_guard issue_guard(issue_mutex_);
            if (closing_ || pipe_ == INVALID_HANDLE_VALUE) return ReadStatus::Closed;
            ResetEvent(read_event_);
            if (!ReadFile(pipe_, bytes + got, size - got, nullptr, &ov) && GetLastError() != ERROR_IO_PENDING)
                return ReadStatus::Closed;   // ERROR_BROKEN_PIPE, ERROR_PIPE_NOT_CONNECTED, ERROR_INVALID_HANDLE, ...
        }
        for (;;) {
            // The first-byte timeout runs only while nothing of this read has arrived.
            const bool timed = got == 0 && first_byte_timeout_ms != INFINITE;
            DWORD wait_ms = should_abort ? kPollMs : INFINITE;
            if (timed) {
                const ULONGLONG elapsed = GetTickCount64() - start;
                const DWORD left = elapsed >= first_byte_timeout_ms ? 0 : static_cast<DWORD>(first_byte_timeout_ms - elapsed);
                wait_ms = std::min(wait_ms, left);
            }
            const DWORD wait = WaitForSingleObject(read_event_, wait_ms);
            if (wait == WAIT_OBJECT_0) {
                DWORD n = 0;
                if (!GetOverlappedResult(pipe_, &ov, &n, FALSE) || n == 0) return ReadStatus::Closed;
                got += n;
                break;
            }
            ReadStatus stop = ReadStatus::Closed;   // WAIT_FAILED
            if (wait == WAIT_TIMEOUT) {
                if (should_abort && should_abort()) stop = ReadStatus::Aborted;
                else if (timed && GetTickCount64() - start >= first_byte_timeout_ms) stop = ReadStatus::Timeout;
                else continue;
            }
            // Cancel the read and wait for it to finish: its OVERLAPPED lives in this stack frame.
            CancelIoEx(pipe_, &ov);
            DWORD n = 0;
            if (GetOverlappedResult(pipe_, &ov, &n, TRUE)) {
                if (n == 0) return ReadStatus::Closed;
                got += n;   // the data beat the cancel: keep it and finish the read, so the stream stays in step
                break;
            }
            return GetLastError() == ERROR_OPERATION_ABORTED ? stop : ReadStatus::Closed;
        }
    }
    return ReadStatus::Ok;
}

HANDLE create_pipe_instance(const std::wstring& name, bool first_instance, DWORD* error, const std::wstring& user_sid) {
    // An explicit DACL. The default one admits the creator's owner besides SYSTEM and the Administrators, and the owner
    // of an elevated program is the Administrators group: a host that an elevated program started would shut out the
    // same user's other programs (research 01, section 4.9).
    const std::wstring sddl = L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;" + (user_sid.empty() ? current_user_sid() : user_sid) + L")";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
        if (error) *error = GetLastError();
        return INVALID_HANDLE_VALUE;
    }
    SECURITY_ATTRIBUTES attributes{sizeof attributes, descriptor, FALSE};
    const DWORD open_mode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first_instance ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0u);
    const HANDLE pipe = CreateNamedPipeW(name.c_str(), open_mode,
                                         PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                         PIPE_UNLIMITED_INSTANCES, 64 * 1024, 64 * 1024, 0, &attributes);
    const DWORD err = pipe == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    LocalFree(descriptor);
    if (error) *error = err;
    return pipe;
}

} // namespace kokoro_sapi
