#include "g2p.h"
#include <windows.h>
#include "espeak_g2p.h"
#include "logger.h"
#include "paths.h"

namespace kokoro_sapi::host {

namespace {
const char* dialect_name(bool british) { return british ? "en-gb" : "en-us"; }

// The two files of a dialect, or the first that is missing.
std::wstring missing_lexicon(const std::wstring& dir, bool british) {
    for (const wchar_t* f : british ? std::initializer_list<const wchar_t*>{L"gb_gold.json", L"gb_silver.json"}
                                    : std::initializer_list<const wchar_t*>{L"us_gold.json", L"us_silver.json"}) {
        const std::wstring path = join_path(dir, f);
        if (!file_exists(path)) return path;
    }
    return {};
}
} // namespace

void G2P::load(const std::wstring& lexicon_dir, bool preload_british) {
    std::lock_guard lock(mutex_);
    std::string error;
    const LARGE_INTEGER t0 = [] { LARGE_INTEGER t{}; QueryPerformanceCounter(&t); return t; }();
    const bool ok = english_.load(lexicon_dir, error,
                                  preload_british ? g2p_en::EnglishG2P::Preload::gb : g2p_en::EnglishG2P::Preload::us);
    LARGE_INTEGER t1{}, freq{};
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&freq);
    const double ms = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
    const bool b = preload_british;
    state_[b] = ok ? State::ready : State::failed;
    // The other dialect loads on first use; a missing file is known now, and its voices go to eSpeak NG from the start.
    const std::wstring other_missing = missing_lexicon(lexicon_dir, !b);
    if (!other_missing.empty()) state_[!b] = State::failed;
    if (ok) {
        global_log().log("English lexicons (%s) loaded in %.0f ms, %.1f MB", dialect_name(b), ms,
                         static_cast<double>(english_.memory_bytes()) / 1048576.0);
    } else {
        global_log().log("English lexicons (%s) failed to load from %ls: %s; %s voices use eSpeak NG alone",
                         dialect_name(b), lexicon_dir.c_str(), error.c_str(), dialect_name(b));
    }
    if (!other_missing.empty()) {
        global_log().log("English lexicon %ls is missing; %s voices use eSpeak NG alone", other_missing.c_str(),
                         dialect_name(!b));
    }
    const auto said = [&](bool british) -> std::string {
        switch (state_[british]) {
        case State::ready: return std::string(dialect_name(british)) + " lexicon";
        case State::failed: return std::string(dialect_name(british)) + " eSpeak NG only (lexicon failed)";
        default: return std::string(dialect_name(british)) + " lexicon on first use";
        }
    };
    describe_ = "English: " + said(false) + ", " + said(true);
}

bool G2P::lexicon_ready(bool british) {
    std::lock_guard lock(mutex_);
    State& s = state_[british];
    if (s == State::untried) {
        std::string error;
        if (english_.ensure_loaded(british, error)) {
            s = State::ready;
            global_log().log("English lexicons (%s) loaded on first use, %.1f MB in all", dialect_name(british),
                             static_cast<double>(english_.memory_bytes()) / 1048576.0);
        } else {
            s = State::failed;
            global_log().log("English lexicons (%s) failed to load: %s; %s voices use eSpeak NG alone",
                             dialect_name(british), error.c_str(), dialect_name(british));
        }
    }
    return s == State::ready;
}

bool G2P::phonemes(const VoiceInfo& voice, std::string_view text, std::vector<std::string>& chunks, std::string& error) {
    chunks.clear();
    std::string one;
    if (voice.english()) {
        const bool british = voice.espeak == "en-gb";
        // An added voice was trained on eSpeak NG's phonemes, not the lexicons'.
        if (!voice.added() && lexicon_ready(british)) {
            chunks = english_.phonemize_chunks(text, british, espeak_word_fallback);
            return true;
        }
        if (!espeak_english_g2p(text, british, one, error, voice.added())) return false;
    } else if (!espeak_g2p(text, voice.espeak, one, error)) {
        return false;
    }
    if (!one.empty()) chunks.push_back(std::move(one));
    return true;
}

} // namespace kokoro_sapi::host
