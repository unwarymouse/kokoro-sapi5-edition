#include "voice_catalogue.h"
#include <windows.h>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <json.hpp>
#include "paths.h"
#include "utf.h"

namespace kokoro_sapi {

namespace {
using json = nlohmann::json;
constexpr size_t kMaxFileBytes = 1u << 20;

bool valid_id(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    for (const char c : id)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

bool same_ascii(std::wstring_view a, std::wstring_view b) {
    return a.size() == b.size() &&
           CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

// The string member `key` of `voice`; false when it is missing or not a string (or, `required`, empty).
bool member_string(const json& voice, const char* key, bool required, std::string& out) {
    const auto it = voice.find(key);
    if (it == voice.end()) { out.clear(); return !required; }
    if (!it->is_string()) return false;
    out = it->get<std::string>();
    return !required || !out.empty();
}
} // namespace

const VoiceInfo* VoiceCatalogue::find(std::wstring_view id) const {
    for (const VoiceInfo& v : voices)
        if (same_ascii(v.id, id)) return &v;
    return nullptr;
}

std::wstring model_dir_of(const std::wstring& install_dir) { return join_path(install_dir, L"model"); }
std::wstring catalogue_path(const std::wstring& model_dir) { return join_path(model_dir, kCatalogueFileName); }

bool parse_voice_catalogue(std::string_view text, VoiceCatalogue& out, std::string& error) {
    try {
        const json j = json::parse(text.begin(), text.end(), nullptr, false);
        if (j.is_discarded() || !j.is_object()) { error = "the voice catalogue is not a JSON object"; return false; }
        const auto list = j.find("voices");
        if (list == j.end() || !list->is_array() || list->empty()) { error = "the voice catalogue has no \"voices\" list"; return false; }
        VoiceCatalogue c;
        for (size_t i = 0; i < list->size(); ++i) {
            const json& v = (*list)[i];
            const std::string where = "voice " + std::to_string(i + 1);
            if (!v.is_object()) { error = where + " is not an object"; return false; }
            std::string id, name;
            VoiceInfo info;
            if (!member_string(v, "id", true, id) || !valid_id(id)) { error = where + ": no valid \"id\" (a-z, 0-9, _)"; return false; }
            const std::string named = where + " (" + id + ")";
            if (!member_string(v, "name", true, name)) { error = named + ": no \"name\""; return false; }
            if (!member_string(v, "language", true, info.language)) { error = named + ": no \"language\""; return false; }
            if (!member_string(v, "espeak", true, info.espeak)) { error = named + ": no \"espeak\""; return false; }
            if (!member_string(v, "gender", true, info.gender) || (info.gender != "female" && info.gender != "male")) {
                error = named + ": \"gender\" is not \"female\" or \"male\"";
                return false;
            }
            if (!member_string(v, "grade", false, info.grade)) { error = named + ": \"grade\" is not a string"; return false; }
            info.id = to_utf16(id);
            info.name = to_utf16(name);
            if (c.find(info.id)) { error = named + ": the id is listed twice"; return false; }
            c.voices.push_back(std::move(info));
        }
        c.default_voice = c.voices.front().id;
        if (const auto d = j.find("default"); d != j.end()) {
            const VoiceInfo* named = d->is_string() ? c.find(to_utf16(d->get<std::string>())) : nullptr;
            if (!named) { error = "the catalogue's \"default\" is not one of its voices"; return false; }
            c.default_voice = named->id;
        }
        out = std::move(c);
        return true;
    } catch (const std::exception& e) {
        error = std::string("the voice catalogue cannot be read: ") + e.what();
        return false;
    }
}

std::wstring added_voices_dir(const std::wstring& model_dir) {
    const std::wstring root = parent_directory(model_dir);
    return root.empty() || root == model_dir ? std::wstring() : join_path(root, kVoicesFolderName);
}

namespace {
struct AddedLanguage { wchar_t letter; const char* language; const char* espeak; };
// The first letter of Kokoro's voice ids, for the languages this product speaks (voices.json).
constexpr AddedLanguage kAddedLanguages[] = {
    {L'a', "en-US", "en-us"}, {L'b', "en-GB", "en-gb"}, {L'e', "es-ES", "es"}, {L'f', "fr-FR", "fr-fr"},
    {L'h', "hi-IN", "hi"},    {L'i', "it-IT", "it"},    {L'p', "pt-BR", "pt-br"},
};

const AddedLanguage* language_of(std::wstring_view id) {
    for (const AddedLanguage& l : kAddedLanguages)
        if (!id.empty() && id[0] == l.letter) return &l;
    return nullptr;
}

// The names of the folders in `dir` that may be added voices, sorted.
std::vector<std::wstring> added_ids(const std::wstring& dir) {
    std::vector<std::wstring> ids;
    if (dir.empty()) return ids;
    WIN32_FIND_DATAW found{};
    const HANDLE find = FindFirstFileW(join_path(dir, L"*").c_str(), &found);
    if (find == INVALID_HANDLE_VALUE) return ids;
    do {
        std::wstring name = found.cFileName;
        for (wchar_t& c : name)
            if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');   // a folder made by hand
        if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && valid_added_id(name)) ids.push_back(std::move(name));
    } while (FindNextFileW(find, &found));
    FindClose(find);
    std::sort(ids.begin(), ids.end());
    return ids;
}

// What tells one state of the added voices from another: their ids and the times and sizes of their files.
unsigned long long added_stamp(const std::wstring& dir) {
    unsigned long long hash = 14695981039346656037ull;   // FNV-1a
    const auto mix = [&hash](unsigned long long value) { hash = (hash ^ value) * 1099511628211ull; };
    for (const std::wstring& id : added_ids(dir)) {
        for (const wchar_t c : id) mix(c);
        for (const wchar_t* extension : {L".onnx", L".bin"}) {
            WIN32_FILE_ATTRIBUTE_DATA data{};
            if (!GetFileAttributesExW(join_path(join_path(dir, id), id + extension).c_str(), GetFileExInfoStandard, &data)) data = {};
            mix(data.ftLastWriteTime.dwHighDateTime);
            mix(data.ftLastWriteTime.dwLowDateTime);
            mix(data.nFileSizeLow);
        }
    }
    return hash;
}
} // namespace

bool valid_added_id(std::wstring_view id) {
    if (id.size() < 4 || id.size() > 64 || !language_of(id) || (id[1] != L'f' && id[1] != L'm') || id[2] != L'_') return false;
    return std::all_of(id.begin(), id.end(), [](wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'_'; });
}

VoiceInfo added_voice(const std::wstring& id, const std::wstring& folder) {
    VoiceInfo v;
    const AddedLanguage* language = language_of(id);
    v.id = id;
    v.language = language ? language->language : "";
    v.espeak = language ? language->espeak : "";
    v.gender = id.size() > 1 && id[1] == L'f' ? "female" : "male";
    v.folder = folder;
    bool start = true;   // "am_old_tom" -> "Old Tom"
    for (const wchar_t c : id.substr(std::min<size_t>(3, id.size()))) {
        if (c == L'_') { start = true; continue; }
        if (start && !v.name.empty()) v.name += L' ';
        v.name += start && c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - L'a' + L'A') : c;
        start = false;
    }
    if (v.name.empty()) v.name = id;
    return v;
}

void append_added_voices(const std::wstring& voices_dir, VoiceCatalogue& c) {
    for (const std::wstring& id : added_ids(voices_dir)) {
        const std::wstring folder = join_path(voices_dir, id);
        if (c.find(id) || !file_exists(join_path(folder, id + L".onnx")) || !file_exists(join_path(folder, id + L".bin"))) continue;
        c.voices.push_back(added_voice(id, folder));
    }
}

namespace {
// load_voice_catalogue; `opened` is false when the file could not even be opened.
bool load_file(const std::wstring& path, VoiceCatalogue& out, std::string& error, bool& opened) {
    std::ifstream in(path, std::ios::binary);
    opened = static_cast<bool>(in);
    if (!opened) { error = "cannot open " + to_utf8(path); return false; }
    std::string text;
    char buffer[16384];
    while (in.read(buffer, sizeof buffer) || in.gcount() > 0) {
        text.append(buffer, static_cast<size_t>(in.gcount()));
        if (text.size() > kMaxFileBytes) { error = to_utf8(path) + " is larger than 1 MB"; return false; }
    }
    if (!parse_voice_catalogue(text, out, error)) {
        error = to_utf8(path) + ": " + error;
        return false;
    }
    append_added_voices(added_voices_dir(parent_directory(path)), out);
    return true;
}
} // namespace

bool load_voice_catalogue(const std::wstring& path, VoiceCatalogue& out, std::string& error) {
    bool opened = false;
    return load_file(path, out, error, opened);
}

const VoiceCatalogue& VoiceCatalogueCache::current(const std::wstring& path, std::string& problem) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    unsigned long long stamp = 0;   // the file's last-write time; 0: no file
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) && !(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        stamp = (static_cast<unsigned long long>(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
    const unsigned long long added = added_stamp(added_voices_dir(parent_directory(path)));
    const bool known = seen_ && stamp == last_write_ && added == added_ && path == path_;
    // Whatever kept the file from being opened (another program holding it) may pass without its last-write time changing.
    if (known && (stamp == 0 || !(unopened_ || catalogue_.empty()))) return catalogue_;
    if (path != path_) catalogue_ = VoiceCatalogue{};   // another install folder: nothing of the old one applies
    seen_ = true;
    path_ = path;
    last_write_ = stamp;
    added_ = added;
    VoiceCatalogue fresh;
    std::string error;
    bool opened = false;
    if (load_file(path, fresh, error, opened)) catalogue_ = std::move(fresh);
    else if (!known) problem = error;
    unopened_ = !opened;
    return catalogue_;
}

} // namespace kokoro_sapi
