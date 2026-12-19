#include "voice_catalogue.h"
#include <windows.h>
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
    const bool known = seen_ && stamp == last_write_ && path == path_;
    // Whatever kept the file from being opened (another program holding it) may pass without its last-write time changing.
    if (known && (stamp == 0 || !(unopened_ || catalogue_.empty()))) return catalogue_;
    if (path != path_) catalogue_ = VoiceCatalogue{};   // another install folder: nothing of the old one applies
    seen_ = true;
    path_ = path;
    last_write_ = stamp;
    VoiceCatalogue fresh;
    std::string error;
    bool opened = false;
    if (load_file(path, fresh, error, opened)) catalogue_ = std::move(fresh);
    else if (!known) problem = error;
    unopened_ = !opened;
    return catalogue_;
}

} // namespace kokoro_sapi
