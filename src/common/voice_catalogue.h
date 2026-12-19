#pragma once
#include <string>
#include <string_view>
#include <vector>

// The voice catalogue: Kokoro has one model and a fixed set of voices (style vectors), listed in voices.json beside
// the model (data/voices.json in the repository, <install>\model\voices.json once installed):
//   { "version": 1, "default": "af_heart",
//     "voices": [ { "id": "af_heart", "name": "Heart", "language": "en-US", "espeak": "en-us",
//                   "gender": "female", "grade": "A" }, ... ] }
// The engine resolves the user's voice against it, the host accepts the voices it lists, the settings window lists
// them. Other keys are ignored.
namespace kokoro_sapi {

struct VoiceInfo {
    std::wstring id;        // "af_heart": the style file <id>.bin and the SYNTH voice id; [a-z0-9_], 1..64 characters
    std::wstring name;      // "Heart", for people
    std::string language;   // BCP-47: "en-US", "en-GB", "es-ES", "fr-FR", "it-IT", "pt-BR", "hi-IN"
    std::string espeak;     // the espeak-ng voice for its phonemes: "en-us", "en-gb", "es", "fr-fr", "it", "pt-br", "hi"
    std::string gender;     // "female" or "male"
    std::string grade;      // hexgrad's quality grade ("A", "C+"); empty when ungraded
    bool english() const { return language.size() >= 2 && (language[0] == 'e' || language[0] == 'E') && (language[1] == 'n' || language[1] == 'N'); }
};

struct VoiceCatalogue {
    std::vector<VoiceInfo> voices;   // in file order
    std::wstring default_voice;      // "default": always one of `voices` in a loaded catalogue
    // The voice with this id (compared without regard to ASCII case); nullptr when there is none.
    const VoiceInfo* find(std::wstring_view id) const;
    bool empty() const { return voices.empty(); }
};

constexpr wchar_t kCatalogueFileName[] = L"voices.json";
constexpr wchar_t kModelFileName[] = L"kokoro-v1.0.onnx";   // <model_dir>\kokoro-v1.0.onnx, the fp32 model
constexpr wchar_t kVoicesFolderName[] = L"voices";          // <model_dir>\voices\<id>.bin
constexpr wchar_t kDefaultVoiceId[] = L"af_heart";   // the catalogue's default and the token's DefaultVoice

// <install_dir>\model: the model, its voices\<id>.bin and voices.json (read-only, written by Setup).
std::wstring model_dir_of(const std::wstring& install_dir);
// <model_dir>\voices.json
std::wstring catalogue_path(const std::wstring& model_dir);

// Parses a catalogue. Fails, with a one-line error and `out` untouched, on invalid JSON, a missing or empty "voices"
// array, a voice without a valid id (see VoiceInfo), name, language, espeak or gender ("female"/"male"), a grade that is
// not a string (absent counts as empty), two voices with one id, or a "default" that is not one of them (an absent
// "default" means the first voice).
bool parse_voice_catalogue(std::string_view json, VoiceCatalogue& out, std::string& error);
// Reads and parses the file (at most 1 MB). A missing file fails with "cannot open <path>".
bool load_voice_catalogue(const std::wstring& path, VoiceCatalogue& out, std::string& error);

// Re-reads the file when its last-write time changes (one GetFileAttributesEx per call), as LexiconCache does; one per
// engine instance, not thread-safe. A file that cannot be read keeps the catalogue in use (empty before the first good
// read) and sets `problem` once per change of state, for the caller to log.
class VoiceCatalogueCache {
public:
    const VoiceCatalogue& current(const std::wstring& path, std::string& problem);
private:
    std::wstring path_; VoiceCatalogue catalogue_; unsigned long long last_write_ = 0; bool seen_ = false;
    bool unopened_ = false;   // the file was there and could not be opened: tried again at each call
};

} // namespace kokoro_sapi
