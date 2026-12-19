// Test voice (spec 3.3b): a sentence spoken with the selected voice straight through its host, played with waveOut.
#include "voice_test.h"
#include <cstdint>
#include <functional>
#include <list>
#include <string>
#include <system_error>
#include <utility>
#include <vector>
#include "protocol.h"
#include "pcm.h"
#include "text_split.h"
#include "utf.h"

namespace kokoro_sapi::settings {

namespace {
constexpr DWORD kPieceTimeoutMs = 90000;   // the engine's limit for one piece (speak.cpp)

// waveOutGetErrorTextW's text without its closing full stop (the status line adds one).
std::wstring wave_error(MMRESULT code) {
    wchar_t text[MAXERRORLENGTH] = {};
    std::wstring message = waveOutGetErrorTextW(code, text, MAXERRORLENGTH) == MMSYSERR_NOERROR && text[0]
                               ? std::wstring(text)
                               : L"sound device error " + std::to_wstring(code);
    while (!message.empty() && (message.back() == L'.' || message.back() == L' ' || message.back() == L'\r' || message.back() == L'\n'))
        message.pop_back();
    return message;
}

// The default output device, opened at the first block: 16-bit mono at that block's rate. Each block is a WAVEHDR of
// its own, unprepared once it has played. `wave` is the tester's handle, which stop() resets from the UI thread (under
// `mutex`); closing resets it too, so whatever is queued ends at once. Once `abort` is set (stop() sets it before it
// takes the mutex) no block is queued any more, so nothing starts playing after stop() returns.
class Playback {
public:
    Playback(bool play, const std::atomic<bool>& abort, std::mutex& mutex, HWAVEOUT& wave)
        : play_(play), abort_(abort), mutex_(mutex), wave_(wave) {}
    Playback(const Playback&) = delete;
    Playback& operator=(const Playback&) = delete;
    ~Playback() { close(); }

    bool opened() const { return rate_ != 0; }
    uint32_t rate() const { return rate_; }

    // Queues `pcm`. False with `error` when the device cannot be opened or written. Without play, or once the test is
    // aborted, nothing is done (true: the caller's next read reports the abort).
    bool write(std::vector<int16_t> pcm, uint32_t rate, std::wstring& error) {
        if (!play_ || pcm.empty()) return true;
        if (!event_ && !(event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr))) {
            error = L"no event for the sound device could be created";
            return false;
        }
        std::lock_guard lock(mutex_);
        if (abort_) return true;   // under the mutex: stop() has reset the device or is about to; nothing new is queued
        if (!wave_) {
            WAVEFORMATEX format{};
            format.wFormatTag = WAVE_FORMAT_PCM;
            format.nChannels = 1;
            format.nSamplesPerSec = rate;
            format.wBitsPerSample = 16;
            format.nBlockAlign = 2;
            format.nAvgBytesPerSec = rate * 2;
            HWAVEOUT device = nullptr;
            const MMRESULT opened = waveOutOpen(&device, WAVE_MAPPER, &format, reinterpret_cast<DWORD_PTR>(event_), 0, CALLBACK_EVENT);
            if (opened != MMSYSERR_NOERROR) {
                error = wave_error(opened);
                return false;
            }
            wave_ = device;
            rate_ = rate;
        }
        reap();
        Block& block = blocks_.emplace_back();
        block.pcm = std::move(pcm);
        block.header.lpData = reinterpret_cast<LPSTR>(block.pcm.data());
        block.header.dwBufferLength = static_cast<DWORD>(block.pcm.size() * sizeof(int16_t));
        MMRESULT result = waveOutPrepareHeader(wave_, &block.header, sizeof block.header);
        if (result == MMSYSERR_NOERROR) {
            result = waveOutWrite(wave_, &block.header, sizeof block.header);
            if (result != MMSYSERR_NOERROR) waveOutUnprepareHeader(wave_, &block.header, sizeof block.header);
        }
        if (result != MMSYSERR_NOERROR) {
            blocks_.pop_back();
            error = wave_error(result);
            return false;
        }
        return true;
    }

    // Waits until every queued block has played (the event, 100 ms slices); false when `aborted` said so first.
    bool drain(const std::function<bool()>& aborted) {
        for (;;) {
            {
                std::lock_guard lock(mutex_);
                reap();
                if (blocks_.empty()) return true;
            }
            if (aborted()) return false;
            WaitForSingleObject(event_, 100);
        }
    }

private:
    struct Block {
        WAVEHDR header{};
        std::vector<int16_t> pcm;
    };

    void reap() {   // under mutex_
        for (auto it = blocks_.begin(); it != blocks_.end();) {
            if (!(it->header.dwFlags & WHDR_DONE)) {
                ++it;
                continue;
            }
            waveOutUnprepareHeader(wave_, &it->header, sizeof it->header);
            it = blocks_.erase(it);
        }
    }

    void close() {
        {
            std::lock_guard lock(mutex_);
            if (wave_) {
                waveOutReset(wave_);   // every queued block comes back marked done
                for (Block& block : blocks_) waveOutUnprepareHeader(wave_, &block.header, sizeof block.header);
                blocks_.clear();
                waveOutClose(wave_);
                wave_ = nullptr;
            }
        }
        if (event_) CloseHandle(event_);
        event_ = nullptr;
    }

    bool play_;
    const std::atomic<bool>& abort_;
    std::mutex& mutex_;
    HWAVEOUT& wave_;
    HANDLE event_ = nullptr;
    std::list<Block> blocks_;   // a list: a queued WAVEHDR never moves
    uint32_t rate_ = 0;
};
} // namespace

VoiceTester::~VoiceTester() { stop(); }

bool VoiceTester::start(const VoiceTestRequest& request, HWND notify, UINT done_message) {
    stop();
    abort_ = false;
    result_ = {};
    const unsigned generation = ++generation_;
    try {
        thread_ = std::thread([this, request, notify, done_message, generation] {
            try {
                result_ = run(request);
            } catch (...) {   // nothing may leave the thread
                result_ = {Outcome::Failed, L"the test failed unexpectedly", 0};
            }
            PostMessageW(notify, done_message, generation, 0);   // the last act: the UI thread joins after it
        });
    } catch (...) {
        return false;
    }
    running_ = true;
    return true;
}

void VoiceTester::stop() {
    abort_ = true;
    {
        std::lock_guard lock(wave_mutex_);
        if (wave_) waveOutReset(wave_);   // what is queued ends now, not when the worker gets to it
    }
    if (thread_.joinable()) thread_.join();
    running_ = false;
}

VoiceTester::Result VoiceTester::finish() {
    if (thread_.joinable()) thread_.join();   // it has posted its last message: this returns at once
    running_ = false;
    return result_;
}

// One SYNTH request at a time: the next sentence is sent when the previous one's DONE arrives, so it is synthesised
// while its predecessor plays. Frames are read as the engine's collect() reads them.
VoiceTester::Result VoiceTester::run(const VoiceTestRequest& request) {
    Result r;
    const std::function<bool()> aborted = [this] { return abort_.load(); };
    HostClient client;
    std::wstring error;
    switch (client.connect(request.where, kHostConnectTimeoutMs, aborted, error)) {
        case HostClient::ConnectResult::Ok: break;
        case HostClient::ConnectResult::Aborted: r.outcome = Outcome::Stopped; return r;
        case HostClient::ConnectResult::Timeout:
            r.outcome = Outcome::StartFailed;
            r.error = L"the voice host did not answer within 30 s";
            return r;
        case HostClient::ConnectResult::HostFailed:
            r.outcome = Outcome::StartFailed;
            r.error = error.empty() ? std::wstring(L"the voice host did not start") : error;
            return r;
    }
    const auto end = [&r](Outcome outcome, std::wstring why) {
        r.outcome = outcome;
        r.error = std::move(why);
    };
    uint32_t in_flight = 0;
    {
        Playback playback(request.play, abort_, wave_mutex_, wave_);
        r.outcome = Outcome::Finished;
        bool pause_before = false;
        for (const TextSpan& span : split_sentences(request.text, 200, request.language)) {
            if (aborted()) {
                end(Outcome::Stopped, {});
                break;
            }
            const std::wstring piece = request.text.substr(span.offset, span.length);
            if (piece.empty()) continue;
            if (pause_before && request.sentence_pause_ms > 0 && playback.opened()) {
                std::vector<int16_t> silence(static_cast<size_t>(playback.rate()) * static_cast<size_t>(request.sentence_pause_ms) / 1000);
                if (!playback.write(std::move(silence), playback.rate(), error)) {
                    end(Outcome::PlayFailed, error);
                    break;
                }
            }
            proto::SynthRequest synth;
            synth.request_id = client.next_request_id();
            synth.voice_id = request.voice_id;
            synth.speed = request.speed;
            synth.text = to_utf8(piece);
            if (!client.send_synth(synth)) {
                end(Outcome::Failed, L"the voice host was lost");
                break;
            }
            in_flight = synth.request_id;
            std::string host_error;   // the last Error frame's message for this request (or for none)
            const ULONGLONG deadline = GetTickCount64() + kPieceTimeoutMs;
            while (in_flight != 0 && r.outcome == Outcome::Finished) {
                const ULONGLONG now = GetTickCount64();
                if (now >= deadline) {
                    end(Outcome::Failed, L"the voice host did not finish a sentence within 90 s");
                    break;
                }
                proto::Frame frame;
                const PipeStream::ReadStatus status = client.read(frame, static_cast<DWORD>(deadline - now), aborted);
                if (status == PipeStream::ReadStatus::Aborted) {
                    end(Outcome::Stopped, {});
                } else if (status == PipeStream::ReadStatus::Timeout) {
                    continue;   // the deadline, checked above
                } else if (status != PipeStream::ReadStatus::Ok) {
                    in_flight = 0;   // the pipe is gone: nothing to cancel
                    end(Outcome::Failed, L"the voice host was lost");
                } else if (frame.type == proto::MsgType::Audio) {
                    proto::AudioFrame audio;
                    if (!proto::decode_audio(frame.payload, audio) || audio.request_id != in_flight) continue;
                    if (request.gain != 1.0f) apply_gain_limited(audio.pcm, request.gain);
                    r.samples += audio.pcm.size();
                    if (aborted()) end(Outcome::Stopped, {});
                    else if (!playback.write(std::move(audio.pcm), audio.sample_rate, error)) end(Outcome::PlayFailed, error);
                } else if (frame.type == proto::MsgType::Done) {
                    proto::DoneMsg done;
                    if (!proto::decode_done(frame.payload, done) || done.request_id != in_flight) continue;
                    in_flight = 0;
                    if (done.status == proto::kDoneCancelled) end(Outcome::Stopped, {});
                    else if (done.status != proto::kDoneOk) {
                        while (!host_error.empty() && (host_error.back() == '.' || host_error.back() == ' ')) host_error.pop_back();   // the status line adds the full stop
                        end(Outcome::Failed, L"the voice host could not synthesize the sentence" + (host_error.empty() ? std::wstring() : L": " + to_utf16(host_error)));
                    }
                } else if (frame.type == proto::MsgType::Error) {
                    proto::ErrorMsg host;
                    if (proto::decode_error(frame.payload, host) && (host.request_id == in_flight || host.request_id == 0)) host_error = host.message;
                }
            }
            if (r.outcome != Outcome::Finished) break;
            pause_before = span.sentence_end;
        }
        if (r.outcome == Outcome::Finished && !playback.drain(aborted)) end(Outcome::Stopped, {});
    }   // the playback ends here: reset and closed
    if (in_flight != 0) client.send_cancel(in_flight);   // the host stops synthesising what nobody waits for
    client.close();   // the host stays for the engine and exits when idle
    return r;
}

} // namespace kokoro_sapi::settings
