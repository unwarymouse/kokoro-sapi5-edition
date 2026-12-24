#pragma once
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "logger.h"
#include "pipe_io.h"
#include "synth_backend.h"

namespace kokoro_sapi::host {

struct ServerOptions {
    std::wstring pipe_name;
    int idle_seconds = 600;
    // When given: true once this host is no longer the one the voice's clients accept (another install has taken over).
    // Asked only while no client is connected; such a host then exits after a few seconds instead of idle_seconds, as
    // it would hold the pipe name against the host those clients want.
    std::function<bool()> superseded;
};

class Server {
public:
    Server(const ServerOptions& opts, ISynthBackend& synth, Logger& log);
    ~Server();
    bool listen(std::wstring& error);                       // first pipe instance; false = another host owns the name
                                                            // (then GetLastError() == ERROR_ACCESS_DENIED) or a pipe error
    void set_ready(bool ok, const std::string& error);      // after the model load; releases connections waiting in HELLO
    int run();                                              // accept loop until shutdown or idle; returns 0
    void request_shutdown();
private:
    // One client. serve()'s thread reads from it; a writer thread of its own writes the frames other threads post,
    // in order, so a client that reads slowly or not at all (a paused SAPI voice) holds up no other client.
    // Lock order: out_mutex is never held together with queue_mutex_, and no pipe I/O runs under either.
    struct Connection {
        struct OutFrame { proto::MsgType type{}; std::vector<uint8_t> payload; };
        Connection(HANDLE h, Logger& logger) : stream(h), log(logger) {}
        PipeStream stream;
        Logger& log;
        std::atomic<bool> closed{false};                    // gone or let go: post() refuses frames, its synthesis stops
        std::atomic<bool> finished{false};                  // serve() has returned: its thread can be joined at once
        std::thread writer;                                 // started and joined by serve()
        std::mutex out_mutex;                               // guards the members up to out_stop
        std::condition_variable out_cv;                     // a frame posted or written, or abandon()
        std::deque<OutFrame> out_queue;
        size_t out_bytes = 0;                               // queued frames, headers included
        bool out_writing = false;                           // the writer is writing a frame it took off out_queue
        bool out_stop = false;                              // set by abandon(): the queue is dropped and stays empty
        bool post(proto::MsgType t, std::vector<uint8_t> p);   // queues a frame for the writer; false when closed
        bool flush(DWORD timeout_ms);                       // waits until everything posted is written (or dropped)
        void abandon();                                     // closed, queue dropped, stream closed: ends the reader and the writer
        void finish();                                      // end of serve(): a short flush, abandon(), joins the writer
        void write_loop();                                  // the writer thread
    };
    struct Job { std::shared_ptr<Connection> conn; proto::SynthRequest req; std::shared_ptr<std::atomic<bool>> cancelled; };
    struct Session { std::shared_ptr<Connection> conn; std::thread thread; };
    void serve(std::shared_ptr<Connection> conn);           // one thread per connection (plus its writer)
    bool answer_hello(Connection& conn, const std::vector<uint8_t>& payload);   // false: close the connection
    void queue_synth(const std::shared_ptr<Connection>& conn, const std::vector<uint8_t>& payload);
    // The single synthesis thread. Clients take turns: after a job it takes the oldest queued one of another client, else
    // the front one, so one client that queued much holds up another's sentence only by the job that is running. The front
    // job is passed over at most once: nobody starves. The thread clears the backend's cancel (ISynthBackend::reset_cancel)
    // under queue_mutex_ as it takes a job; cancel_jobs_of flags the running job and calls ISynthBackend::cancel under the
    // same lock, so a cancel ends the inference of the job it was meant for and never the next one (spec 3.4b B). Every way
    // a job ends early comes through cancel_jobs_of: a CANCEL, and the end of serve() (its client gone, or abandoned by
    // stop_all).
    void worker();
    void process(const Job& job);
    void cancel_jobs_of(const Connection* conn, uint32_t request_id /*0 = all*/);
    bool idle_expired();
    void reap_sessions();                                   // joins the threads of connections that have ended
    void stop_all();                                        // closes every pipe instance, joins every thread (writers via serve)
    ServerOptions opts_; ISynthBackend& synth_; Logger& log_;
    HANDLE listening_ = INVALID_HANDLE_VALUE;               // the instance currently waiting in ConnectNamedPipe
    HANDLE stop_event_ = nullptr; HANDLE ready_event_ = nullptr;
    std::atomic<bool> ready_ok_{false}; std::string ready_error_;
    std::atomic<int> connections_{0}; std::atomic<ULONGLONG> last_activity_{0};
    std::mutex queue_mutex_; std::condition_variable queue_cv_; std::deque<Job> queue_; std::shared_ptr<std::atomic<bool>> current_cancel_; const Connection* current_conn_ = nullptr; uint32_t current_id_ = 0;
    std::atomic<bool> stopping_{false}; std::thread worker_;
    std::vector<Session> sessions_;                         // touched only by the thread in run()
};

} // namespace kokoro_sapi::host
