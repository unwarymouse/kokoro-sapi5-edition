#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <exception>
#include <new>
#include "audio_trim.h"
#include "espeak_g2p.h"
#include "kokoro_model.h"
#include "logger.h"
#include "paths.h"
#include "pcm.h"
#include "protocol.h"
#include "rate_map.h"
#include "synth_backend.h"
#include "tokenizer.h"
#include "utf.h"
#include "voice_catalogue.h"
#include "voice_store.h"
#ifdef KOKORO_HAVE_G2P_EN
#include "g2p.h"
#endif

namespace kokoro_sapi::host {

namespace {
constexpr size_t kChunkSamples = proto::kOutputSampleRate / 2;   // the audio of a run goes out in frames of 500 ms

double ms_since(const LARGE_INTEGER& t0) {
    LARGE_INTEGER now{}, freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    return static_cast<double>(now.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
}

LARGE_INTEGER now_ticks() {
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return t;
}

size_t code_points(const std::string& utf8) {
    size_t n = 0;
    for (const unsigned char c : utf8) n += (c & 0xC0) != 0x80;
    return n;
}

class KokoroBackend final : public ISynthBackend {
public:
    const char* name() const override { return name_.c_str(); }

    bool load(const BackendPaths& paths, const SynthTuning& tuning, std::string& error) override {
        try {
            VoiceCatalogue c;
            if (!load_voice_catalogue(catalogue_path(paths.model_dir), c, error)) return false;
            if (!espeak_initialize(paths.espeak_data, error)) return false;
            if (!model_.load(join_path(paths.model_dir, kModelFileName), module_directory(nullptr), tuning, error)) return false;
            voices_.set_directory(join_path(paths.model_dir, kVoicesFolderName));
            catalogue_ = std::move(c);
            name_ = "kokoro (" + model_.describe() + ")";
            return true;
        } catch (const std::bad_alloc&) {
            error = "out of memory while loading the model";
        } catch (const std::exception& e) {
            error = std::string("loading failed: ") + e.what();
        }
        return false;
    }

    bool has_voice(const std::string& voice_id) const override {
        return !voice_id.empty() && catalogue_.find(to_utf16(voice_id)) != nullptr;
    }

    void cancel() override {
        cancelled_ = true;
        model_.cancel();
    }

    void reset_cancel() override {
        model_.reset_cancel();
        cancelled_ = false;
    }

    uint32_t synthesize(const std::string& voice_id, const std::string& text, float speed, const std::function<bool()>& stop,
                        const std::function<void(std::vector<int16_t>&&)>& on_audio, std::string& error) override {
        try {
            return synthesize_impl(voice_id, text, speed, stop, on_audio, error);
        } catch (const std::bad_alloc&) {
            error = "out of memory";
        } catch (const std::exception& e) {
            error = std::string("synthesis failed: ") + e.what();
        } catch (...) {
            error = "synthesis failed";
        }
        return cancelled_ || (stop && stop()) ? proto::kDoneCancelled : proto::kDoneError;
    }

private:
    // The Kokoro phonemes of `text` for `voice`'s language.
    bool phonemes_of(const VoiceInfo& voice, const std::string& text, std::string& phonemes, std::string& error) {
        if (voice.english()) {
            const bool british = voice.espeak == "en-gb";
#ifdef KOKORO_HAVE_G2P_EN
            phonemes = g2p::english_phonemes(text, british, espeak_word_fallback);
            return true;
#else
            return espeak_english_g2p(text, british, phonemes, error);
#endif
        }
        return espeak_g2p(text, voice.espeak, phonemes, error);
    }

    uint32_t synthesize_impl(const std::string& voice_id, const std::string& text, float speed, const std::function<bool()>& stop,
                             const std::function<void(std::vector<int16_t>&&)>& on_audio, std::string& error) {
        const auto halted = [&] { return cancelled_.load() || (stop && stop()); };
        const VoiceInfo* voice = catalogue_.find(to_utf16(voice_id));
        if (!voice) { error = "unknown voice " + voice_id; return proto::kDoneError; }
        if (!model_.loaded()) { error = "the model is not loaded"; return proto::kDoneError; }
        const LARGE_INTEGER t0 = now_ticks();
        std::string phonemes;
        if (!phonemes_of(*voice, text, phonemes, error)) return proto::kDoneError;
        const std::vector<int64_t> ids = tokenize(phonemes);
        // Punctuation and spaces alone carry no sound: the model would render a short breath of noise for them.
        if (std::all_of(ids.begin(), ids.end(), is_pause_token)) return halted() ? proto::kDoneCancelled : proto::kDoneOk;
        const float pace = clamp_kokoro_speed(speed);
        const std::vector<std::vector<int64_t>> pieces = split_tokens(ids);
        size_t samples_out = 0;
        double first_audio_ms = -1.0;
        std::vector<float> audio;
        for (const std::vector<int64_t>& piece : pieces) {
            if (halted()) return proto::kDoneCancelled;
            const float* style = voices_.style(voice->id, piece.size(), error);
            if (!style) return proto::kDoneError;
            const KokoroModel::Result r = model_.run(with_pads(piece), style, pace, audio, error);
            if (r == KokoroModel::Result::cancelled || halted()) return proto::kDoneCancelled;
            if (r == KokoroModel::Result::error) return proto::kDoneError;
            const auto [begin, end] = trim_silence(audio.data(), audio.size());
            for (size_t at = begin; at < end; at += kChunkSamples) {
                if (halted()) return proto::kDoneCancelled;
                const size_t n = std::min(kChunkSamples, end - at);
                if (first_audio_ms < 0) first_audio_ms = ms_since(t0);
                on_audio(to_pcm16(audio.data() + at, n));
                samples_out += n;
            }
        }
        const double synth_ms = ms_since(t0);
        const double audio_ms = static_cast<double>(samples_out) * 1000.0 / proto::kOutputSampleRate;
        global_log().log("synth %s: %zu chars, %zu tokens, %zu runs, audio %.0f ms, synth %.0f ms, first audio %.0f ms, rtf %.3f",
                         voice_id.c_str(), code_points(text), ids.size(), pieces.size(), audio_ms, synth_ms,
                         first_audio_ms < 0 ? synth_ms : first_audio_ms, audio_ms > 0 ? synth_ms / audio_ms : 0.0);
        return halted() ? proto::kDoneCancelled : proto::kDoneOk;
    }

    std::string name_ = "kokoro";
    VoiceCatalogue catalogue_;
    KokoroModel model_;
    VoiceStore voices_;
    std::atomic<bool> cancelled_{false};
};
} // namespace

std::unique_ptr<ISynthBackend> make_kokoro_backend() { return std::make_unique<KokoroBackend>(); }

} // namespace kokoro_sapi::host
