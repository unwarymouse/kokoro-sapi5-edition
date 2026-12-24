#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <exception>
#include <map>
#include <mutex>
#include <new>
#include <set>
#include <thread>
#include "audio_trim.h"
#include "espeak_g2p.h"
#include "g2p.h"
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

constexpr ULONGLONG kKeepUnusedMs = 60000;   // a second model that has not spoken for this long is freed
// An added voice that failed is tried again after this long, and after twice as long each further time: what stopped it
// may pass without its files changing (short memory, another program holding a file).
constexpr ULONGLONG kRetryMs = 5000, kMaxRetryMs = 15 * 60000;

// An added voice's model and style table.
struct AddedVoice {
    std::wstring id;
    unsigned long long stamp = 0;
    std::unique_ptr<KokoroModel> model;
    std::vector<float> table;
};

// Changes when one of the voice's files does (a voice added again under the same id).
unsigned long long files_stamp(const VoiceInfo& v) {
    unsigned long long stamp = 0;
    for (const wchar_t* extension : {L".onnx", L".bin"}) {
        WIN32_FILE_ATTRIBUTE_DATA d{};
        if (!GetFileAttributesExW(join_path(v.folder, v.id + extension).c_str(), GetFileExInfoStandard, &d)) continue;
        stamp = stamp * 1099511628211ull + (static_cast<unsigned long long>(d.ftLastWriteTime.dwHighDateTime) << 32 | d.ftLastWriteTime.dwLowDateTime) + d.nFileSizeLow;
    }
    return stamp;
}

bool load_added(const VoiceInfo& v, const SynthTuning& tuning, AddedVoice& out, std::string& error) {
    out.id = v.id;
    out.stamp = files_stamp(v);
    if (!VoiceStore::read_added(join_path(v.folder, v.id + L".bin"), out.table, error)) return false;
    out.model = std::make_unique<KokoroModel>();
    return out.model->load(join_path(v.folder, v.id + L".onnx"), module_directory(nullptr), tuning, error);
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
            paths_ = paths;
            tuning_ = tuning;
            const VoiceCatalogue& c = catalogue_.current(catalogue_path(paths.model_dir), error);
            if (c.empty()) return false;
            if (!espeak_initialize(paths.espeak_data, error)) return false;
            // English lexicons for the default voice's dialect now, the other's on first use; one that fails leaves
            // its voices on eSpeak NG alone (logged, and in the name). Read while ONNX Runtime builds its session
            // (they share nothing): the host is ready that much sooner (about 120 ms).
            const VoiceInfo* def = c.find(c.default_voice);
            const bool british = def && def->espeak == "en-gb";
            const std::wstring lexicon_dir = join_path(paths.model_dir, kLexiconFolderName);
            std::exception_ptr lexicon_failure;
            std::thread lexicons([&] {
                try {
                    g2p_.load(lexicon_dir, british);
                } catch (...) {
                    lexicon_failure = std::current_exception();
                }
            });
            bool model_loaded = false;
            try {
                const VoiceInfo* first = paths.first_voice.empty() ? nullptr : c.find(paths.first_voice);
                model_loaded = (first && first->added() && use_added(*first)) || use_stock(error);
            } catch (...) {
                lexicons.join();   // a thread left joinable would end the process
                throw;
            }
            lexicons.join();
            if (lexicon_failure) std::rethrow_exception(lexicon_failure);
            if (!model_loaded) return false;
            voices_.set_directory(join_path(paths.model_dir, kVoicesFolderName));
            name_ = "kokoro (" + (stock_ ? *stock_ : *added_->model).describe() + "; " + g2p_.describe() + ")";
            return true;
        } catch (const std::bad_alloc&) {
            error = "out of memory while loading the model";
        } catch (const std::exception& e) {
            error = std::string("loading failed: ") + e.what();
        }
        return false;
    }

    bool has_voice(const std::string& voice_id) const override {
        return !voice_id.empty() && find_voice(catalogue(), voice_id) != nullptr;
    }

    void cancel() override {
        std::lock_guard lock(models_mutex_);
        cancelled_ = true;
        if (stock_) stock_->cancel();
        if (added_) added_->model->cancel();
    }

    void reset_cancel() override {
        std::lock_guard lock(models_mutex_);
        if (stock_) stock_->reset_cancel();
        if (added_) added_->model->reset_cancel();
        cancelled_ = false;
    }

    uint32_t synthesize(const std::string& voice_id, const std::string& text, float speed, const std::function<bool()>& stop,
                        const std::function<void(std::vector<int16_t>&&)>& on_audio, std::string& error, uint32_t flags = 0) override {
        try {
            return synthesize_impl(voice_id, text, speed, stop, on_audio, error, flags);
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
    // The catalogue as the files are now. Called by the loader thread in load(), then by the synthesis thread alone.
    const VoiceCatalogue& catalogue() const {
        std::string problem;
        const VoiceCatalogue& c = catalogue_.current(catalogue_path(paths_.model_dir), problem);
        if (!problem.empty()) global_log().log("voice catalogue: %s", problem.c_str());
        return c;
    }

    // The voice of a request. An added voice that was there and is gone (removed while a program reads a document with it,
    // or between the two moves of a replacement) is the default voice: the program asks for it until its text ends.
    const VoiceInfo* find_voice(const VoiceCatalogue& voices, const std::string& voice_id) const {
        const VoiceInfo* voice = voices.find(to_utf16(voice_id));
        if (voice && voice->added()) seen_added_.insert(voice_id);
        if (!voice && seen_added_.contains(voice_id)) voice = voices.find(voices.default_voice);
        return voice;
    }

    // Puts a loaded model in its place, where cancel() reaches it; a cancel that came while it loaded applies to it.
    template <typename T>
    void install(std::unique_ptr<T>& place, std::unique_ptr<T> fresh, KokoroModel* model) {
        std::lock_guard lock(models_mutex_);
        if (cancelled_ && model) model->cancel();
        place.swap(fresh);
    }

    // Kokoro's own model, loaded when it is not yet.
    bool use_stock(std::string& error) {
        stock_used_ = GetTickCount64();
        if (stock_) return true;
        const LARGE_INTEGER t0 = now_ticks();
        auto model = std::make_unique<KokoroModel>();
        if (!model->load(join_path(paths_.model_dir, kModelFileName), module_directory(nullptr), tuning_, error)) return false;
        KokoroModel* raw = model.get();
        install(stock_, std::move(model), raw);
        global_log().log("Kokoro's model loaded in %.0f ms", ms_since(t0));
        return true;
    }

    void added_failed(const std::wstring& id, unsigned long long stamp, const std::string& error) {
        const auto before = failures_.find(id);
        const bool again = before != failures_.end() && before->second.stamp == stamp;
        const ULONGLONG retry_ms = again ? std::min(before->second.retry_ms * 2, kMaxRetryMs) : kRetryMs;
        failures_[id] = {stamp, GetTickCount64(), retry_ms};
        global_log().log("the added voice %ls cannot speak, the default voice does instead: %s", id.c_str(), error.c_str());
    }

    // The added voice's model and table, loaded when they are not yet (in place of another added voice's). False, logged,
    // when its files cannot be used: not tried again until they change or some time has passed.
    bool use_added(const VoiceInfo& v) {
        const unsigned long long stamp = files_stamp(v);
        if (added_ && added_->id == v.id && added_->stamp == stamp) {
            added_used_ = GetTickCount64();   // only for a voice that speaks: one that fails must not keep another's model
            return true;
        }
        // Kept when the model loads: it may still fail to run (synthesize_impl).
        const auto failed = failures_.find(v.id);
        if (failed != failures_.end() && failed->second.stamp == stamp && GetTickCount64() - failed->second.at < failed->second.retry_ms) return false;
        const LARGE_INTEGER t0 = now_ticks();
        auto fresh = std::make_unique<AddedVoice>();
        std::string error;
        bool loaded = false;
        try {
            loaded = load_added(v, tuning_, *fresh, error);
        } catch (const std::exception& e) {
            error = e.what();
        }
        if (!loaded) {
            fresh.reset();   // its memory, before the default voice's model may have to load
            added_failed(v.id, stamp, error);
            return false;
        }
        KokoroModel* raw = fresh->model.get();
        install(added_, std::move(fresh), raw);
        added_used_ = GetTickCount64();
        global_log().log("the model of the added voice %ls loaded in %.0f ms", v.id.c_str(), ms_since(t0));
        return true;
    }

    // Two models are about 800 MB: the one not in use goes when it has been silent for a while.
    void free_unused(bool using_added) {
        const ULONGLONG now = GetTickCount64();
        if (using_added && stock_ && now - stock_used_ > kKeepUnusedMs) install<KokoroModel>(stock_, nullptr, nullptr);
        if (!using_added && added_ && now - added_used_ > kKeepUnusedMs) install<AddedVoice>(added_, nullptr, nullptr);
    }

    uint32_t synthesize_impl(const std::string& voice_id, const std::string& text, float speed, const std::function<bool()>& stop,
                             const std::function<void(std::vector<int16_t>&&)>& on_audio, std::string& error, uint32_t flags) {
        const auto halted = [&] { return cancelled_.load() || (stop && stop()); };
        const VoiceCatalogue& voices = catalogue();
        const VoiceInfo* voice = find_voice(voices, voice_id);
        if (!voice) { error = "unknown voice " + voice_id; return proto::kDoneError; }
        if (voice->added() && !use_added(*voice)) voice = voices.find(voices.default_voice);
        if (!voice->added() && !use_stock(error)) return proto::kDoneError;
        free_unused(voice->added());
        KokoroModel* model = voice->added() ? added_->model.get() : stock_.get();
        const LARGE_INTEGER t0 = now_ticks();
        std::vector<std::string> chunks;
        if (!g2p_.phonemes(*voice, text, chunks, error)) return proto::kDoneError;
        const double g2p_ms = ms_since(t0);
        // A voice of Kokoro's whose file is missing or damaged: the default voice speaks its phonemes, as for an added one.
        if (!voice->added() && voice->id != voices.default_voice && !voices_.style(voice->id, 1, error)) {
            global_log().log("the voice %ls cannot speak, the default voice does instead: %s", voice->id.c_str(), error.c_str());
            error.clear();
            voice = voices.find(voices.default_voice);
        }
        // One model run per piece: each of the G2P's chunks (English comes in KPipeline's chunks of at most 510
        // phonemes), cut further only if it is still too long for the model.
        std::vector<std::vector<int64_t>> pieces;
        size_t tokens = 0;
        for (const std::string& chunk : chunks) {
            for (std::vector<int64_t>& p : split_tokens(tokenize(chunk))) {
                // Punctuation and spaces alone (a whole chunk, or what a cut left over) carry no sound: the model would
                // render a short breath of noise for them.
                if (std::all_of(p.begin(), p.end(), is_pause_token)) continue;
                tokens += p.size();
                pieces.push_back(std::move(p));
            }
        }
        if (pieces.empty()) return halted() ? proto::kDoneCancelled : proto::kDoneOk;
        const float pace = clamp_kokoro_speed(speed);
        size_t samples_out = 0;
        double first_audio_ms = -1.0;
        std::vector<float> audio;
        for (size_t run = 0; run < pieces.size(); ++run) {
            const std::vector<int64_t>& piece = pieces[run];
            if (halted()) return proto::kDoneCancelled;
            const auto render = [&] {
                const float* style = voice->added() ? added_->table.data() + style_row(piece.size()) * kStyleDim
                                                    : voices_.style(voice->id, piece.size(), error);
                return style ? model->run(with_pads(piece), style, pace, audio, error) : KokoroModel::Result::error;
            };
            KokoroModel::Result r = render();
            if (voice->added() && r == KokoroModel::Result::ok &&
                !std::all_of(audio.begin(), audio.end(), [](float s) { return std::isfinite(s); })) {
                error = "its model gives no sound (not a number)";
                r = KokoroModel::Result::error;
            }
            // An added voice whose model loads but does not run: the default voice speaks this run and the rest (the
            // phonemes are of the same alphabet).
            if (voice->added() && r == KokoroModel::Result::error && !halted()) {
                added_failed(added_->id, added_->stamp, error);
                install<AddedVoice>(added_, nullptr, nullptr);
                error.clear();
                voice = voices.find(voices.default_voice);
                if (!use_stock(error)) return proto::kDoneError;
                model = stock_.get();
                r = render();
            }
            if (r == KokoroModel::Result::cancelled || halted()) return proto::kDoneCancelled;
            if (r == KokoroModel::Result::error) return proto::kDoneError;
            // A join (protocol.h): the first run's start or the last run's end goes on from or into another
            // piece mid-phrase, so less silence stays there.
            const size_t lead = run == 0 && (flags & proto::kSynthJoinPrev) ? kTrimJoinLeadKeep : kTrimLeadKeep;
            const size_t tail = run + 1 == pieces.size() && (flags & proto::kSynthJoinNext) ? kTrimJoinTailKeep : kTrimTailKeep;
            const auto [begin, end] = trim_silence(audio.data(), audio.size(), lead, tail);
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
        global_log().log("synth %s: %zu chars, %zu tokens, %zu runs, audio %.0f ms, synth %.0f ms, g2p %.1f ms, first audio %.0f ms, rtf %.3f",
                         voice_id.c_str(), code_points(text), tokens, pieces.size(), audio_ms, synth_ms, g2p_ms,
                         first_audio_ms < 0 ? synth_ms : first_audio_ms, audio_ms > 0 ? synth_ms / audio_ms : 0.0);
        return halted() ? proto::kDoneCancelled : proto::kDoneOk;
    }

    std::string name_ = "kokoro";
    BackendPaths paths_;
    SynthTuning tuning_;
    mutable VoiceCatalogueCache catalogue_;
    std::mutex models_mutex_;                 // the two pointers below, against cancel() from another thread
    std::unique_ptr<KokoroModel> stock_;      // Kokoro's own model, for every voice of voices.json
    std::unique_ptr<AddedVoice> added_;       // the added voice that spoke last
    ULONGLONG stock_used_ = 0, added_used_ = 0;
    // The added voices that failed, by id, for two programs may each speak with one: its files then, when, and how long
    // it is left alone from then on.
    struct Failure { unsigned long long stamp = 0; ULONGLONG at = 0, retry_ms = kRetryMs; };
    std::map<std::wstring, Failure> failures_;
    mutable std::set<std::string> seen_added_;   // the added voices that requests named while they were there
    VoiceStore voices_;
    G2P g2p_;
    std::atomic<bool> cancelled_{false};
};
} // namespace

std::unique_ptr<ISynthBackend> make_kokoro_backend() { return std::make_unique<KokoroBackend>(); }

bool check_added_voice(const std::wstring& folder, const SynthTuning& tuning, std::string& error) {
    const std::wstring id = folder.substr(folder.find_last_of(L"\\/") + 1);
    if (!valid_added_id(id)) { error = "the folder's name is no voice id: " + to_utf8(id); return false; }
    AddedVoice voice;
    if (!load_added(added_voice(id, folder), tuning, voice, error)) return false;
    const std::vector<int64_t> ids = tokenize("h\u0259l\u02c8O, w\u02c8\u025c\u0279ld.");   // "Hello, world."
    std::vector<float> audio;
    if (voice.model->run(with_pads(ids), voice.table.data() + style_row(ids.size()) * kStyleDim, 1.0f, audio, error) != KokoroModel::Result::ok)
        return false;
    float peak = 0;
    for (const float s : audio) {
        if (!std::isfinite(s)) { error = "the voice's model gives no sound (not a number)"; return false; }
        peak = std::max(peak, std::abs(s));
    }
    if (audio.size() < proto::kOutputSampleRate / 5 || peak < 0.005f) { error = "the voice's model gives no sound"; return false; }
    return true;
}

} // namespace kokoro_sapi::host
