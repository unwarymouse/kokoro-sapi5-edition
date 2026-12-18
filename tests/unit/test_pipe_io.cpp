#include <doctest.h>
#include <windows.h>
#include <atomic>
#include <thread>
#include "pipe_io.h"

using namespace kokoro_sapi;
using namespace kokoro_sapi::proto;

static std::wstring unique_pipe_name() {
    return L"\\\\.\\pipe\\KokoroTTS.test." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
}

TEST_CASE("frames travel both ways and a timeout returns Timeout") {
    const std::wstring name = unique_pipe_name();
    DWORD err = 0;
    HANDLE server_handle = create_pipe_instance(name, true, &err);
    REQUIRE(server_handle != INVALID_HANDLE_VALUE);
    // doctest assertions belong on the test thread: the server thread records its results in plain bools.
    bool srv_hello = false, srv_wrote_hello = false, srv_ping = false, srv_pong1 = false, srv_pong2 = false;
    std::thread server([&] {
        OVERLAPPED ov{}; ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ConnectNamedPipe(server_handle, &ov) && GetLastError() == ERROR_PIPE_CONNECTED) SetEvent(ov.hEvent);   // the client was first
        WaitForSingleObject(ov.hEvent, 5000);
        CloseHandle(ov.hEvent);
        PipeStream s(server_handle);
        Frame f;
        srv_hello = s.read_frame(f, 5000) == PipeStream::ReadStatus::Ok && f.type == MsgType::Hello;
        HelloOk hi; hi.backend = "v";
        srv_wrote_hello = s.write_frame(MsgType::HelloOk, encode_hello_ok(hi));
        srv_ping = s.read_frame(f, 5000) == PipeStream::ReadStatus::Ok && f.type == MsgType::Ping;
        srv_pong1 = s.write_frame(MsgType::Pong, {});
        Sleep(400);                                                        // client times out meanwhile
        srv_pong2 = s.write_frame(MsgType::Pong, {});
    });
    HANDLE ch = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 100 && ch == INVALID_HANDLE_VALUE; ++i) {
        ch = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (ch == INVALID_HANDLE_VALUE) Sleep(20);
    }
    REQUIRE(ch != INVALID_HANDLE_VALUE);
    PipeStream c(ch);
    CHECK(c.write_frame(MsgType::Hello, encode_hello()));
    Frame f;
    REQUIRE(c.read_frame(f, 5000) == PipeStream::ReadStatus::Ok);
    HelloOk ho; REQUIRE(decode_hello_ok(f.payload, ho)); CHECK(ho.backend == "v"); CHECK(ho.sample_rate == 24000);
    CHECK(c.write_frame(MsgType::Ping, {}));
    REQUIRE(c.read_frame(f, 5000) == PipeStream::ReadStatus::Ok);
    CHECK(f.type == MsgType::Pong);
    CHECK(c.read_frame(f, 100) == PipeStream::ReadStatus::Timeout);     // nothing for 400 ms
    REQUIRE(c.read_frame(f, 5000) == PipeStream::ReadStatus::Ok);       // the late Pong
    server.join();
    CHECK(srv_hello); CHECK(srv_wrote_hello); CHECK(srv_ping); CHECK(srv_pong1); CHECK(srv_pong2);
    CHECK(c.read_frame(f, 1000) == PipeStream::ReadStatus::Closed);     // server side closed
}

TEST_CASE("should_abort ends a wait with Aborted") {
    const std::wstring name = unique_pipe_name();
    DWORD err = 0;
    HANDLE server_handle = create_pipe_instance(name, true, &err);
    REQUIRE(server_handle != INVALID_HANDLE_VALUE);
    std::thread server([&] {
        OVERLAPPED ov{}; ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ConnectNamedPipe(server_handle, &ov) && GetLastError() == ERROR_PIPE_CONNECTED) SetEvent(ov.hEvent);   // the client was first
        WaitForSingleObject(ov.hEvent, 5000); CloseHandle(ov.hEvent);
        PipeStream s(server_handle);
        Sleep(1500);
    });
    HANDLE ch = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 100 && ch == INVALID_HANDLE_VALUE; ++i) {
        ch = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (ch == INVALID_HANDLE_VALUE) Sleep(20);
    }
    REQUIRE(ch != INVALID_HANDLE_VALUE);
    PipeStream c(ch);
    std::atomic<bool> abort{false};
    const ULONGLONG t0 = GetTickCount64();
    std::thread trigger([&] { Sleep(200); abort = true; });
    Frame f;
    CHECK(c.read_frame(f, INFINITE, [&] { return abort.load(); }) == PipeStream::ReadStatus::Aborted);
    CHECK(GetTickCount64() - t0 < 1000);
    trigger.join(); server.join();
}

TEST_CASE("a second first-instance pipe is refused") {
    const std::wstring name = unique_pipe_name();
    DWORD err = 0;
    HANDLE a = create_pipe_instance(name, true, &err);
    REQUIRE(a != INVALID_HANDLE_VALUE);
    HANDLE b = create_pipe_instance(name, true, &err);
    CHECK(b == INVALID_HANDLE_VALUE);
    CHECK(err == ERROR_ACCESS_DENIED);
    CloseHandle(a);
}
