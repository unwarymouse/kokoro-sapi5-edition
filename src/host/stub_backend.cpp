#include <windows.h>
#include <atomic>
#include <cmath>
#include "paths.h"
#include "protocol.h"
#include "rate_map.h"
#include "synth_backend.h"
#include "utf.h"
#include "voice_catalogue.h"

namespace kokoro_sapi::host {

namespace {
constexpr size_t kMsPerCodePoint = 50;
constexpr size_t kChunkSamples = proto::kOutputSampleRate / 5;   // 200 ms
constexpr DWORD kWorkDivisor = 20;                              // simulated work: 1/20 of the audio's duration

// The code points of `utf8`; 0 when it is nothing but ASCII whitespace (nothing to say).
size_t code_points(const std::string& utf8) {
    size_t n = 0;
    bool blank = true;
    for (const unsigned char c : utf8) {
        n += (c & 0xC0) != 0x80;   // every byte but a continuation byte starts one
        blank = blank && (c == ' ' || c == '\t' || c == '\r' || c == '\n');
    }
    return blank ? 0 : n;
}

class StubBackend final : public ISynthBackend {
public:
    StubBackend() : cancel_event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~StubBackend() override { if (cancel_event_) CloseHandle(cancel_event_); }
    const char* name() const override { return "stub"; }

    bool load(const BackendPaths& paths, const SynthTuning&, std::string& error) override {
        if (!cancel_event_) { error = "cannot create the cancel event"; return false; }
        VoiceCatalogue c;
        if (!load_voice_catalogue(catalogue_path(paths.model_dir), c, error)) return false;
        catalogue_ = std::move(c);
        return true;
    }

    bool has_voice(const std::string& voice_id) const override {
        return !voice_id.empty() && catalogue_.find(to_utf16(voice_id)) != nullptr;
    }

    void cancel() override { cancelled_ = true; SetEvent(cancel_event_); }
    void reset_cancel() override { cancelled_ = false; ResetEvent(cancel_event_); }

    uint32_t synthesize(const std::string& voice_id, const std::string& text, float speed,
                        const std::function<bool()>& stop,
                        const std::function<void(std::vector<int16_t>&&)>& on_audio, std::string& error, uint32_t = 0) override {
        if (!has_voice(voice_id)) { error = "unknown voice " + voice_id; return proto::kDoneError; }
        const double pace = clamp_kokoro_speed(speed);
        const size_t total = static_cast<size_t>(std::llround(static_cast<double>(code_points(text)) * kMsPerCodePoint *
                                                              proto::kOutputSampleRate / 1000.0 / pace));
        for (size_t done = 0; done < total;) {
            const size_t n = std::min(kChunkSamples, total - done);
            const DWORD work_ms = static_cast<DWORD>(n * 1000 / proto::kOutputSampleRate / kWorkDivisor);
            if (cancelled_ || (stop && stop())) return proto::kDoneCancelled;
            if (work_ms > 0 && WaitForSingleObject(cancel_event_, work_ms) == WAIT_OBJECT_0) return proto::kDoneCancelled;
            if (stop && stop()) return proto::kDoneCancelled;
            on_audio(std::vector<int16_t>(n, 0));
            done += n;
        }
        return cancelled_ ? proto::kDoneCancelled : proto::kDoneOk;
    }

private:
    HANDLE cancel_event_;
    std::atomic<bool> cancelled_{false};
    VoiceCatalogue catalogue_;
};
} // namespace

std::unique_ptr<ISynthBackend> make_stub_backend() { return std::make_unique<StubBackend>(); }

} // namespace kokoro_sapi::host
