#include "server.h"
#include <algorithm>
#include <chrono>

namespace kokoro_sapi::host {

using proto::MsgType;

namespace {
// How long a connection's last frames (a SHUTDOWN's DONE, a refused HELLO's ERROR) may take to leave before its
// pipe is closed regardless.
constexpr DWORD kFlushMs = 2000;
// Clients keep two requests in flight, a few seconds of audio; this much unread means the client is broken.
constexpr size_t kMaxQueuedBytes = size_t{256} << 20;
// How long a superseded host (ServerOptions) waits without a client: past the moment between a host's start and the
// connection of the client that started it, or between two connections of one client.
constexpr ULONGLONG kSupersededIdleMs = 5000;
} // namespace

Server::Server(const ServerOptions& opts, ISynthBackend& synth, Logger& log) : opts_(opts), synth_(synth), log_(log) {
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ready_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    last_activity_ = GetTickCount64();   // so an idle host that never gets a client still exits
}

Server::~Server() {
    stop_all();   // a no-op after run(); joins the worker when run() never ran
    if (stop_event_) CloseHandle(stop_event_);
    if (ready_event_) CloseHandle(ready_event_);
}

bool Server::Connection::post(MsgType t, std::vector<uint8_t> p) {
    if (closed) return false;
    size_t queued = 0;
    {
        std::lock_guard lock(out_mutex);
        if (out_stop) return false;
        out_bytes += proto::kHeaderSize + p.size();
        queued = out_bytes;
        if (queued <= kMaxQueuedBytes) out_queue.push_back(OutFrame{t, std::move(p)});
    }
    if (queued > kMaxQueuedBytes) {
        log.log("a client left %zu MiB unread: closing its connection", queued >> 20);
        abandon();
        return false;
    }
    out_cv.notify_all();   // all: flush() may be waiting on the same condition variable
    return true;
}

bool Server::Connection::flush(DWORD timeout_ms) {
    std::unique_lock lock(out_mutex);
    return out_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this] { return out_queue.empty() && !out_writing; });
}

void Server::Connection::abandon() {
    closed = true;
    {
        std::lock_guard lock(out_mutex);
        out_stop = true;
        out_queue.clear();
        out_bytes = 0;
    }
    out_cv.notify_all();
    stream.close();   // outside the lock: ends the reader's wait and a write blocked on a client that stopped reading
}

void Server::Connection::finish() {
    flush(kFlushMs);
    abandon();
    if (writer.joinable()) writer.join();
}

void Server::Connection::write_loop() {
    for (;;) {
        OutFrame frame;
        {
            std::unique_lock lock(out_mutex);
            out_cv.wait(lock, [this] { return out_stop || !out_queue.empty(); });
            if (out_stop) return;
            frame = std::move(out_queue.front());
            out_queue.pop_front();
            out_bytes -= proto::kHeaderSize + frame.payload.size();
            out_writing = true;
        }
        const bool written = stream.write_frame(frame.type, frame.payload);   // blocks while the client does not read
        {
            std::lock_guard lock(out_mutex);
            out_writing = false;
        }
        out_cv.notify_all();
        if (!written) {   // the client is gone: drop what is queued, stop its synthesis and end its reader
            abandon();
            return;
        }
    }
}

bool Server::listen(std::wstring& error) {
    if (!stop_event_ || !ready_event_) {
        error = L"cannot create the server's events";
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return false;
    }
    DWORD err = ERROR_SUCCESS;
    listening_ = create_pipe_instance(opts_.pipe_name, true, &err);
    if (listening_ == INVALID_HANDLE_VALUE) {
        error = err == ERROR_ACCESS_DENIED ? std::wstring(L"another host owns this pipe")
                                           : L"cannot create the pipe (error " + std::to_wstring(err) + L")";
        SetLastError(err);   // main exits 0 when another host owns the voice, 3 on any other failure
        return false;
    }
    worker_ = std::thread(&Server::worker, this);
    return true;
}

void Server::set_ready(bool ok, const std::string& error) {
    ready_error_ = error;
    ready_ok_ = ok;
    SetEvent(ready_event_);   // after both stores: a thread woken by the event sees them
}

void Server::request_shutdown() { SetEvent(stop_event_); }

int Server::run() {
    const HANDLE connect_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!connect_event) log_.log("CreateEvent failed (error %lu): exiting", GetLastError());
    const HANDLE waits[2] = {connect_event, stop_event_};
    bool stop = connect_event == nullptr;
    while (!stop && WaitForSingleObject(stop_event_, 0) != WAIT_OBJECT_0) {
        reap_sessions();
        OVERLAPPED ov{};
        ov.hEvent = connect_event;
        ResetEvent(connect_event);
        bool connected = ConnectNamedPipe(listening_, &ov) != FALSE;   // overlapped: normally FALSE plus a reason
        const DWORD err = connected ? ERROR_SUCCESS : GetLastError();
        if (err == ERROR_PIPE_CONNECTED) {
            connected = true;   // the client opened the pipe before this call; the event is never set
        } else if (err == ERROR_IO_PENDING) {
            for (;;) {
                const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 1000);
                if (w == WAIT_OBJECT_0) {
                    DWORD n = 0;
                    connected = GetOverlappedResult(listening_, &ov, &n, FALSE) != FALSE;
                    break;
                }
                if (w == WAIT_TIMEOUT) {
                    reap_sessions();
                    if (idle_expired()) {
                        log_.log("idle exit: no client for %llu s", (GetTickCount64() - last_activity_) / 1000);
                        request_shutdown();
                    }
                    continue;
                }
                // Shutdown (or a failed wait): cancel the connect and let it finish, its OVERLAPPED lives here.
                if (w != WAIT_OBJECT_0 + 1) log_.log("waiting for clients failed (error %lu): exiting", GetLastError());
                CancelIoEx(listening_, &ov);
                DWORD n = 0;
                GetOverlappedResult(listening_, &ov, &n, TRUE);
                stop = true;
                break;
            }
        } else if (err != ERROR_SUCCESS && err != ERROR_NO_DATA) {
            log_.log("ConnectNamedPipe failed (error %lu): exiting", err);
            break;
        }
        if (stop) break;
        if (!connected) {   // ERROR_NO_DATA and the like: a client came and went, reuse the instance
            DisconnectNamedPipe(listening_);
            continue;
        }
        auto conn = std::make_shared<Connection>(listening_, log_);
        ++connections_;
        DWORD create_error = ERROR_SUCCESS;
        listening_ = create_pipe_instance(opts_.pipe_name, false, &create_error);
        sessions_.push_back(Session{conn, std::thread(&Server::serve, this, conn)});
        if (listening_ == INVALID_HANDLE_VALUE) {
            log_.log("cannot create another pipe instance (error %lu): exiting", create_error);
            break;
        }
    }
    if (connect_event) CloseHandle(connect_event);
    stop_all();
    return 0;
}

void Server::stop_all() {
    if (stop_event_) SetEvent(stop_event_);   // releases connections waiting in HELLO
    if (listening_ != INVALID_HANDLE_VALUE) {
        CloseHandle(listening_);
        listening_ = INVALID_HANDLE_VALUE;
    }
    {
        std::lock_guard lock(queue_mutex_);   // set under the lock, so the worker cannot miss the wakeup
        stopping_ = true;
    }
    queue_cv_.notify_all();
    // Closing the streams first ends every reader's INFINITE wait and every write blocked on a client that stopped
    // reading, and cancels the job the worker is synthesizing; each serve() then joins its writer.
    for (Session& s : sessions_) s.conn->abandon();
    if (worker_.joinable()) worker_.join();
    for (Session& s : sessions_) s.thread.join();
    sessions_.clear();
}

void Server::reap_sessions() {
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        if (it->conn->finished) {
            it->thread.join();
            it = sessions_.erase(it);
        } else {
            ++it;
        }
    }
}

bool Server::idle_expired() {
    if (connections_ > 0) return false;
    {
        std::lock_guard lock(queue_mutex_);
        if (!queue_.empty() || current_conn_) return false;
    }
    const ULONGLONG last = last_activity_.load();   // read before now: a later store cannot make the difference wrap
    const ULONGLONG now = GetTickCount64();
    if (now <= last) return false;
    if (now - last >= static_cast<ULONGLONG>(opts_.idle_seconds) * 1000) return true;
    return now - last >= kSupersededIdleMs && opts_.superseded && opts_.superseded();
}

void Server::serve(std::shared_ptr<Connection> conn) {
    conn->writer = std::thread(&Connection::write_loop, conn.get());   // joined by finish() below
    bool served = false;   // it sent something: a client that refuses this host (another install's) leaves without a byte
    for (bool open = true; open;) {
        proto::Frame f;
        if (conn->stream.read_frame(f, INFINITE) != PipeStream::ReadStatus::Ok) break;
        served = true;
        switch (f.type) {
        case MsgType::Hello:
            open = answer_hello(*conn, f.payload);
            break;
        case MsgType::Synth:
            queue_synth(conn, f.payload);
            break;
        case MsgType::Cancel: {
            uint32_t id = 0;
            if (proto::decode_cancel(f.payload, id)) cancel_jobs_of(conn.get(), id);
            else log_.log("malformed CANCEL (%zu bytes)", f.payload.size());
            break;
        }
        case MsgType::Ping:
            conn->post(MsgType::Pong, {});
            break;
        case MsgType::Shutdown:
            log_.log("SHUTDOWN received: exiting");
            conn->post(MsgType::Done, proto::encode_done({0, proto::kDoneOk}));
            conn->flush(kFlushMs);   // written before the stop closes this pipe
            request_shutdown();
            open = false;
            break;
        default:   // HelloOk, Error, Audio, Done and Pong only travel to clients
            log_.log("ignored a message of type %u from a client", static_cast<unsigned>(f.type));
            break;
        }
    }
    conn->closed = true;   // no new frames from here on, and the worker drops this client's synthesis
    cancel_jobs_of(conn.get(), 0);
    conn->finish();        // what is already queued (a refused HELLO's ERROR) may still leave, briefly
    // Before the count drops: idle_expired must never see 0 with an old time. Not for a client that refused this host:
    // its retries would keep a superseded host, and with it their own failure, alive.
    if (served) last_activity_ = GetTickCount64();
    --connections_;
    conn->finished = true;
}

bool Server::answer_hello(Connection& conn, const std::vector<uint8_t>& payload) {
    uint32_t version = 0;
    if (!proto::decode_hello(payload, version) || version != proto::kProtocolVersion) {
        log_.log("HELLO with unsupported protocol version %u", version);
        conn.post(MsgType::Error, proto::encode_error({0, proto::kErrBadRequest, "unsupported protocol version " + std::to_string(version)}));
        return false;
    }
    const HANDLE waits[2] = {ready_event_, stop_event_};   // ready first: a failed load still reaches the client
    if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) return false;   // stopping before the load ended
    if (!ready_ok_) {
        conn.post(MsgType::Error, proto::encode_error({0, proto::kErrVoiceLoad, ready_error_}));
        return false;
    }
    proto::HelloOk info;
    info.protocol_version = proto::kProtocolVersion;
    info.sample_rate = proto::kOutputSampleRate;
    info.backend = synth_.name();
    return conn.post(MsgType::HelloOk, proto::encode_hello_ok(info));
}

void Server::queue_synth(const std::shared_ptr<Connection>& conn, const std::vector<uint8_t>& payload) {
    proto::SynthRequest req;
    if (!proto::decode_synth(payload, req)) {
        // Every SYNTH gets a DONE: answer the request id that leads the payload, when there is one.
        uint32_t id = 0;
        for (size_t i = payload.size() >= 4 ? 4 : 0; i > 0; --i) id = id << 8 | payload[i - 1];
        log_.log("req %u: malformed SYNTH (%zu bytes)", id, payload.size());
        conn->post(MsgType::Error, proto::encode_error({id, proto::kErrBadRequest, "malformed SYNTH request"}));
        conn->post(MsgType::Done, proto::encode_done({id, proto::kDoneError}));
        return;
    }
    {
        std::lock_guard lock(queue_mutex_);
        queue_.push_back(Job{conn, std::move(req), std::make_shared<std::atomic<bool>>(false)});
    }
    queue_cv_.notify_one();
    last_activity_ = GetTickCount64();
}

void Server::cancel_jobs_of(const Connection* conn, uint32_t request_id) {
    std::vector<Job> dropped;
    {
        std::lock_guard lock(queue_mutex_);
        for (auto it = queue_.begin(); it != queue_.end();) {
            if (it->conn.get() == conn && (request_id == 0 || it->req.request_id == request_id)) {
                dropped.push_back(std::move(*it));
                it = queue_.erase(it);
            } else {
                ++it;
            }
        }
        if (current_cancel_ && current_conn_ == conn && (request_id == 0 || current_id_ == request_id)) {
            *current_cancel_ = true;
            synth_.cancel();   // under the queue lock, like the worker's reset: it meets this job, never the next
        }
    }
    for (const Job& job : dropped) {   // never started; posted outside the queue lock (lock order, see server.h)
        job.conn->post(MsgType::Done, proto::encode_done({job.req.request_id, proto::kDoneCancelled}));
        log_.log("req %u: %zu bytes, 0 chunks, status %u, 0 ms", job.req.request_id, job.req.text.size(),
                 static_cast<unsigned>(proto::kDoneCancelled));
    }
}

void Server::worker() {
    std::weak_ptr<Connection> served;   // the client of the last job; never locked, so no connection ends under queue_mutex_
    for (;;) {
        Job job;
        {
            std::unique_lock lock(queue_mutex_);
            queue_cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) return;
            synth_.reset_cancel();   // under the queue lock: a cancel_jobs_of for the previous job cannot land after it
            // The clients take turns: the oldest job of another client than the last one's, else the oldest of all. Each
            // client's jobs keep their order, and the front one is passed over at most once.
            auto next = std::find_if(queue_.begin(), queue_.end(), [&](const Job& j) {
                return j.conn.owner_before(served) || served.owner_before(j.conn);
            });
            if (next == queue_.end()) next = queue_.begin();
            job = std::move(*next);
            queue_.erase(next);
            served = job.conn;
            current_cancel_ = job.cancelled;
            current_conn_ = job.conn.get();
            current_id_ = job.req.request_id;
        }
        process(job);
        std::lock_guard lock(queue_mutex_);
        current_cancel_.reset();
        current_conn_ = nullptr;
        current_id_ = 0;
    }
}

void Server::process(const Job& job) {
    Connection& conn = *job.conn;
    const uint32_t id = job.req.request_id;
    const ULONGLONG t0 = GetTickCount64();
    uint32_t chunks = 0;
    uint32_t status = proto::kDoneCancelled;   // stays so when cancelled, or its client left, before it started
    int32_t code = proto::kErrSynthesis;
    std::string error;
    if (job.cancelled->load() || conn.closed) {
        // nothing to synthesize
    } else if (!ready_ok_) {   // only a client that skipped HELLO gets here before the load ended
        status = proto::kDoneError;
        code = proto::kErrVoiceLoad;
        error = "the voice is not loaded";
    } else if (!synth_.has_voice(job.req.voice_id)) {
        status = proto::kDoneError;
        code = proto::kErrUnknownVoice;
        error = "unknown voice \"" + job.req.voice_id + "\"";
    } else {
        status = synth_.synthesize(
            job.req.voice_id, job.req.text, job.req.speed, [&] { return job.cancelled->load() || conn.closed.load(); },
            [&](std::vector<int16_t>&& pcm) {
                proto::AudioFrame frame;
                frame.request_id = id;
                frame.chunk_index = chunks;
                frame.sample_rate = proto::kOutputSampleRate;
                frame.pcm = std::move(pcm);
                ++chunks;
                conn.post(MsgType::Audio, proto::encode_audio(frame));   // never blocks: the client's writer sends it
            },
            error, job.req.flags);
    }
    if (status == proto::kDoneError) {
        log_.log("req %u failed: %s", id, error.c_str());
        conn.post(MsgType::Error, proto::encode_error({id, code, error}));
    }
    conn.post(MsgType::Done, proto::encode_done({id, status}));
    log_.log("req %u: %zu bytes, %u chunks, status %u, %llu ms", id, job.req.text.size(), chunks, status, GetTickCount64() - t0);
}

} // namespace kokoro_sapi::host
