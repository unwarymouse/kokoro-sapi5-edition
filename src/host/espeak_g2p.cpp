#include "espeak_g2p.h"
#include <windows.h>
#include <map>
#include <mutex>
#include <espeak-ng/speak_lib.h>
#include "paths.h"
#include "phonemizer.h"
#include "utf.h"

namespace kokoro_sapi::host {

namespace {
namespace ph = phonemizer;

// espeak-ng-data's own files that LoadPhData reads.
constexpr const wchar_t* kEspeakCoreFiles[] = {L"phontab", L"phonindex", L"phondata", L"intonations"};
// eSpeak NG keeps its data path in a char[230] and appends file names to it (speech.h N_PATH_HOME).
constexpr size_t kMaxDataPath = 200;
// IPA, with U+0361 as the tie inside multi-letter phonemes: phonemizer's mode with tie=True (wrapper.py).
constexpr int kPhonemeMode = espeakPHONEMES_IPA | espeakPHONEMES_TIE | (0x0361 << 8);
// No text turns into more clauses than this; a guard against a call that would leave the text pointer where it was.
constexpr int kMaxClauses = 100000;
// The longest run without whitespace eSpeak NG gets, in characters. TranslateWord3 takes prefixes off a word again and
// again and appends each one's phonemes to a buffer of 200 bytes without a check (strcat, translateword.c): "s's's's..."
// overruns the stack from 135 characters on in English, French and Hindi, "nvdanvda..." from 116 in French. No word of
// a language is near this long.
constexpr size_t kMaxWordCharacters = 80;

struct State {
    std::mutex mutex;   // every eSpeak NG call
    bool tried = false, ok = false;
    std::string error;                            // of the failed initialize
    std::map<std::string, std::string> voice_of;  // language -> identifier of the first voice whose first language it is
    std::string language;                         // the one its voice is set for
    std::wstring data_dir;
};
State& state() {
    static State s;
    return s;
}

// espeak-ng-data\<language>_dict ("pt-br": pt_dict) can be read and is not empty. eSpeak NG sets a voice whose dictionary
// it could not load all the same, and then gives no phonemes for any text: the voice would be silent without an error.
bool dictionary_readable(const std::wstring& data_dir, const std::string& language, std::string& error) {
    const std::wstring path = join_path(data_dir, to_utf16(language.substr(0, language.find('-'))) + L"_dict");
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = "cannot open eSpeak NG's dictionary " + to_utf8(path) + " (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    LARGE_INTEGER size{};
    const bool ok = GetFileSizeEx(h, &size) && size.QuadPart > 0;
    CloseHandle(h);
    if (!ok) error = "eSpeak NG's dictionary " + to_utf8(path) + " is empty";
    return ok;
}

// The voice for `language`, under the mutex.
bool select_language(State& s, const std::string& language, std::string& error) {
    if (!s.ok) {
        error = s.tried ? "eSpeak NG did not initialize: " + s.error : "eSpeak NG is not initialized";
        return false;
    }
    if (s.language == language) return true;
    const auto it = s.voice_of.find(language);
    if (it == s.voice_of.end()) {
        error = "eSpeak NG has no voice for the language \"" + language + "\"";
        return false;
    }
    if (!dictionary_readable(s.data_dir, language, error)) return false;   // tried again for the next text
    if (espeak_SetVoiceByName(it->second.c_str()) != EE_OK) {
        s.language.clear();
        error = "eSpeak NG could not load its voice " + it->second + " (language \"" + language + "\")";
        return false;
    }
    s.language = language;
    return true;
}

// A control character that is no whitespace, as a space: text holds none that means anything, but to eSpeak NG they are
// commands. U+0000 ends its text; U+0001 starts an embedded command, whose effect stays for every later text ("B1": each
// punctuation mark is named from then on, through buffers too small for some names); "[" and U+0002 start phoneme codes.
std::string without_controls(std::string text) {
    for (char& c : text)
        if (static_cast<unsigned char>(c) < 0x20 && !(c >= '\t' && c <= '\r')) c = ' ';
    return text;
}

// `chunk` with a space put into every run without whitespace longer than kMaxWordCharacters.
std::string break_long_words(const std::string& chunk) {
    if (chunk.size() <= kMaxWordCharacters) return chunk;
    std::u32string out;
    size_t run = 0;
    for (const char32_t c : ph::to_u32(chunk)) {
        if (ph::is_py_space(c)) {
            run = 0;
        } else if (++run > kMaxWordCharacters) {
            out += U' ';
            run = 1;
        }
        out += c;
    }
    return ph::to_utf8(out);
}

// EspeakWrapper.text_to_phonemes(chunk, tie=True): espeak_TextToPhonemes clause by clause until the text is used up,
// the clauses that gave anything joined by one space. Under the mutex.
std::string text_to_phonemes(const std::string& chunk) {
    const std::string text = break_long_words(without_controls(chunk));
    std::string out;
    const void* ptr = text.c_str();
    for (int n = 0; ptr != nullptr && n < kMaxClauses; ++n) {
        const void* before = ptr;
        const char* phonemes = espeak_TextToPhonemes(&ptr, espeakCHARS_UTF8, kPhonemeMode);
        if (phonemes && *phonemes) {
            if (!out.empty()) out += ' ';
            out += phonemes;
        }
        if (ptr == before && !phonemes) break;   // a decoding failure returns NULL and leaves the pointer
    }
    return out;
}

bool phonemize_locked(State& s, const std::u32string& text, const std::string& language, bool remove_flags,
                      std::u32string& out, std::string& error) {
    if (!select_language(s, language, error)) return false;
    const auto mode = remove_flags ? ph::LanguageSwitch::remove_flags : ph::LanguageSwitch::keep_flags;
    const std::optional<std::u32string> line = ph::phonemize(text, mode, text_to_phonemes);
    out = line ? ph::py_strip(*line) : std::u32string();
    return true;
}
} // namespace

bool espeak_data_problem(const std::wstring& data_dir, std::string& error) {
    if (!directory_exists(data_dir)) {
        error = "the espeak-ng data folder does not exist: " + to_utf8(data_dir);
        return true;
    }
    for (const wchar_t* name : kEspeakCoreFiles) {
        const std::wstring path = join_path(data_dir, name);
        if (!file_exists(path)) {
            error = "espeak-ng data not found: " + to_utf8(path);
            return true;
        }
    }
    return false;
}

bool espeak_initialize(const std::wstring& data_dir, std::string& error) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    if (s.tried) {
        if (!s.ok) error = s.error;
        return s.ok;
    }
    s.tried = true;
    if (espeak_data_problem(data_dir, s.error)) {
        error = s.error;
        return false;
    }
    const std::string path = path_for_ansi_api(data_dir);
    if (path.size() > kMaxDataPath) {
        s.error = "the espeak-ng data folder's path is longer than eSpeak NG accepts (" + std::to_string(kMaxDataPath) +
                  " characters): " + to_utf8(data_dir);
        error = s.error;
        return false;
    }
    if (espeak_Initialize(AUDIO_OUTPUT_SYNCHRONOUS, 0, path.c_str(), espeakINITIALIZE_DONT_EXIT) <= 0) {
        s.error = "espeak_Initialize failed on " + to_utf8(data_dir);
        error = s.error;
        return false;
    }
    // phonemizer's EspeakWrapper.set_voice: the voices as espeak_ListVoices sorts them, each language taken by the
    // first voice whose first language it is (espeak_VOICE.languages: a priority byte, then the language).
    if (const espeak_VOICE** voices = espeak_ListVoices(nullptr)) {
        for (; *voices; ++voices) {
            const espeak_VOICE* v = *voices;
            if (!v->languages || !v->languages[0] || !v->identifier) continue;
            s.voice_of.emplace(std::string(v->languages + 1), std::string(v->identifier));
        }
    }
    if (s.voice_of.empty()) {
        s.error = "eSpeak NG lists no voices in " + to_utf8(data_dir);
        error = s.error;
        return false;
    }
    s.data_dir = data_dir;
    s.ok = true;
    return true;
}

bool espeak_phonemize(std::string_view text, const std::string& language, bool remove_flags, std::string& out,
                      std::string& error) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    std::u32string line;
    if (!phonemize_locked(s, ph::to_u32(text), language, remove_flags, line, error)) return false;
    out = ph::to_utf8(line);
    return true;
}

bool espeak_g2p(std::string_view text, const std::string& language, std::string& phonemes, std::string& error) {
    State& s = state();
    std::u32string raw;
    {
        std::lock_guard lock(s.mutex);
        if (!phonemize_locked(s, ph::misaki_g2p_input(ph::to_u32(text)), language, true, raw, error)) return false;
    }
    phonemes = raw.empty() ? std::string() : ph::to_utf8(ph::misaki_g2p_output(std::move(raw)));
    return true;
}

std::string espeak_word_fallback(std::string_view word, bool british) {
    State& s = state();
    std::u32string raw;
    {
        std::lock_guard lock(s.mutex);
        std::string error;
        if (!phonemize_locked(s, ph::to_u32(word), british ? "en-gb" : "en-us", false, raw, error)) return {};
    }
    return ph::to_utf8(ph::misaki_fallback_output(std::move(raw), british));
}

bool espeak_english_g2p(std::string_view text, bool british, std::string& phonemes, std::string& error) {
    State& s = state();
    std::u32string raw;
    {
        std::lock_guard lock(s.mutex);
        if (!phonemize_locked(s, ph::to_u32(text), british ? "en-gb" : "en-us", false, raw, error)) return false;
    }
    phonemes = ph::to_utf8(ph::misaki_fallback_output(std::move(raw), british));
    return true;
}

} // namespace kokoro_sapi::host
