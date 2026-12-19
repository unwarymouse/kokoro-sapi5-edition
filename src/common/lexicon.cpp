// The speech text rules file (spec 3.4a); see lexicon.h.
#include "lexicon.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <exception>
#include <json.hpp>
#include "bias.h"
#include "paths.h"
#include "utf.h"

namespace kokoro_sapi {

namespace {
using json = nlohmann::json;
using ordered_json = nlohmann::ordered_json;   // keeps the spec's key order in the file

constexpr LONGLONG kMaxLexiconBytes = 16LL * 1024 * 1024;   // far beyond any hand-made list: a stray huge file never stalls Speak

struct LinkName { LinkMode mode; const char* name; };
constexpr LinkName kLinkNames[] = {{LinkMode::Site, "site"}, {LinkMode::Link, "link"}, {LinkMode::Skip, "skip"}, {LinkMode::Full, "full"}};

struct FileHandle {
    explicit FileHandle(HANDLE handle) : h(handle) {}
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
    ~FileHandle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    HANDLE h;
};

enum class ReadResult { Ok, Missing, Failed };

// The whole file. Shared for deleting too, as a file that is being replaced needs (save_lexicon waits out the read).
ReadResult read_file(const std::wstring& path, std::string& bytes, std::string& error) {
    const FileHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (file.h == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return ReadResult::Missing;
        error = "cannot open " + to_utf8(path) + " (error " + std::to_string(code) + ")";
        return ReadResult::Failed;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.h, &size) || size.QuadPart > kMaxLexiconBytes) {
        error = to_utf8(path) + " is unreadable or larger than 16 MB";
        return ReadResult::Failed;
    }
    bytes.assign(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    if (!bytes.empty() && !ReadFile(file.h, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr)) {
        error = "cannot read " + to_utf8(path);
        return ReadResult::Failed;
    }
    bytes.resize(got);
    return ReadResult::Ok;
}

bool write_file(const std::wstring& path, const std::string& bytes) {
    const FileHandle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD written = 0;
    return file.h != INVALID_HANDLE_VALUE && WriteFile(file.h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr)
        && written == bytes.size();
}

const json* member(const json& parent, const char* key) {
    if (!parent.is_object()) return nullptr;
    const auto it = parent.find(key);
    return it == parent.end() ? nullptr : &*it;
}

void read_bool(const json* v, bool& out) {
    if (v && v->is_boolean()) out = v->get<bool>();
}

// An integer, clamped to [low, high]; anything else (text, a fraction, true) keeps `out`.
void read_clamped(const json* v, unsigned low, unsigned high, unsigned& out) {
    if (!v || !v->is_number_integer()) return;
    if (!v->is_number_unsigned()) out = low;   // negative
    else out = static_cast<unsigned>(std::clamp<std::uint64_t>(v->get<std::uint64_t>(), low, high));
}

bool read_text(const json* v, std::wstring& out) {
    if (!v || !v->is_string()) return false;
    out = to_utf16(v->get_ref<const std::string&>());
    return true;
}

// In any order: the settings window may sort the list.
bool same_words(std::vector<std::wstring> a, std::vector<std::wstring> b) {
    if (a.size() != b.size()) return false;
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    return a == b;
}

TextRules rules_from(const json& j) {
    TextRules r;
    if (const json* list = member(j, "replacements"); list && list->is_array()) {
        for (const json& item : *list) {
            Replacement rep;
            if (!read_text(member(item, "from"), rep.from) || rep.from.empty()) continue;
            read_text(member(item, "to"), rep.to);
            read_bool(member(item, "whole_word"), rep.whole_word);
            r.replacements.push_back(std::move(rep));
        }
    }
    if (const json* censor = member(j, "censor")) {
        read_bool(member(*censor, "enabled"), r.censor_enabled);
        read_text(member(*censor, "replacement"), r.censor_replacement);
        if (const json* words = member(*censor, "words"); words && words->is_array()) {
            for (const json& w : *words) {
                std::wstring word;
                if (read_text(&w, word) && !word.empty()) r.censor_words.push_back(std::move(word));
            }
        }
        if (same_words(r.censor_words, default_censor_words())) r.censor_words.clear();
    }
    if (const json* links = member(j, "links"); links && links->is_string()) {
        for (const LinkName& l : kLinkNames)
            if (links->get_ref<const std::string&>() == l.name) r.links = l.mode;
    }
    read_bool(member(j, "numbers"), r.numbers);
    read_bool(member(j, "foreign_scripts"), r.foreign_scripts);   // absent before 1.7: on
    read_bool(member(j, "roman_numerals"), r.roman_numerals);   // absent before 1.6: on
    read_bool(member(j, "symbol_repeats"), r.symbol_repeats);   // absent before 1.6: on
    read_bool(member(j, "symbols"), r.symbols);   // absent in 1.0 files: on
    read_bool(member(j, "repeated_letters"), r.repeated_letters);   // absent in 1.0 and 1.1 files: on, on and 20
    read_bool(member(j, "long_words"), r.long_words);
    read_clamped(member(j, "long_word_limit"), kMinLongWordLimit, kMaxLongWordLimit, r.long_word_limit);
    if (std::wstring bias; read_text(member(j, "bias"), bias)) r.bias = normalize_bias_name(bias);   // absent before 1.3: common
    return r;
}

ordered_json json_from(const TextRules& rules) {
    ordered_json j;
    j["version"] = 1;
    ordered_json list = ordered_json::array();
    for (const Replacement& r : rules.replacements) {
        ordered_json item;
        item["from"] = to_utf8(r.from);
        item["to"] = to_utf8(r.to);
        item["whole_word"] = r.whole_word;
        list.push_back(std::move(item));
    }
    j["replacements"] = std::move(list);
    ordered_json censor;
    censor["enabled"] = rules.censor_enabled;
    censor["replacement"] = to_utf8(rules.censor_replacement);
    ordered_json words = ordered_json::array();
    for (const std::wstring& w : rules.censor_words.empty() ? default_censor_words() : rules.censor_words) words.push_back(to_utf8(w));
    censor["words"] = std::move(words);
    j["censor"] = std::move(censor);
    for (const LinkName& l : kLinkNames)
        if (l.mode == rules.links) j["links"] = l.name;
    j["numbers"] = rules.numbers;
    j["foreign_scripts"] = rules.foreign_scripts;   // before "roman_numerals", as the rule runs before the Roman numerals
    j["roman_numerals"] = rules.roman_numerals;
    j["symbol_repeats"] = rules.symbol_repeats;   // before "symbols", as the rule runs before the symbol runs
    j["symbols"] = rules.symbols;
    j["repeated_letters"] = rules.repeated_letters;
    j["long_words"] = rules.long_words;
    j["long_word_limit"] = rules.long_word_limit;
    j["bias"] = to_utf8(normalize_bias_name(rules.bias));
    return j;
}

// load_lexicon; `opened`: false when the file is there but could not be read (another program holds it), which may pass
// without the file changing.
bool load_rules(const std::wstring& path, TextRules& out, std::string& error, bool& opened) {
    out = TextRules{};
    opened = true;
    try {
        std::string bytes;
        const ReadResult read = read_file(path, bytes, error);
        opened = read != ReadResult::Failed;
        if (read != ReadResult::Ok) return read == ReadResult::Missing;
        const json j = json::parse(bytes, nullptr, false, true);   // no exceptions; comments allowed
        if (j.is_discarded() || !j.is_object()) {
            error = "invalid speech text rules in " + to_utf8(path) + " (not a JSON object)";
            return false;
        }
        out = rules_from(j);
        return true;
    } catch (const std::exception& e) {
        out = TextRules{};
        error = std::string("cannot read the speech text rules: ") + e.what();
        return false;
    }
}

// Moves `from` over `to`. Windows refuses (access denied) while anyone has `to` open, sharing or not: an engine reads
// the file in a moment, so it tries for up to 200 ms.
bool replace_file(const std::wstring& from, const std::wstring& to) {
    for (int attempt = 0;; ++attempt) {
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
        const DWORD code = GetLastError();
        if ((code != ERROR_ACCESS_DENIED && code != ERROR_SHARING_VIOLATION) || attempt == 10) return false;
        Sleep(20);
    }
}
} // namespace

std::wstring lexicon_path() { return join_path(join_path(local_app_data_dir(), L"Kokoro TTS"), L"lexicon.json"); }

bool load_lexicon(const std::wstring& path, TextRules& out, std::string& error) {
    bool opened = false;
    return load_rules(path, out, error, opened);
}

bool save_lexicon(const std::wstring& path, const TextRules& rules, std::string& error) {
    try {
        const std::string text = json_from(rules).dump(2, ' ', false, ordered_json::error_handler_t::replace) + "\n";
        const std::wstring dir = parent_directory(path);
        if (!dir.empty() && !ensure_directory(dir)) {
            error = "cannot create " + to_utf8(dir);
            return false;
        }
        const std::wstring tmp = path + L".tmp";
        if (!write_file(tmp, text)) {
            DeleteFileW(tmp.c_str());
            error = "cannot write " + to_utf8(tmp);
            return false;
        }
        // A file that cannot be read as rules (a comma too many after an edit by hand) still holds the user's
        // replacements, and these rules do not have them: it is kept as lexicon.json.bak.
        TextRules unused;
        std::string problem;
        bool opened = false;
        if (!load_rules(path, unused, problem, opened) && opened && !replace_file(path, path + L".bak")) {
            const DWORD code = GetLastError();   // a .bak that is read-only, held by a program or a folder
            DeleteFileW(tmp.c_str());
            error = to_utf8(path) + " cannot be read as speech text rules, and no copy of it could be kept as " + to_utf8(path) +
                    ".bak (error " + std::to_string(code) + ")";
            return false;
        }
        if (!replace_file(tmp, path)) {
            const DWORD code = GetLastError();
            DeleteFileW(tmp.c_str());
            error = "cannot replace " + to_utf8(path) + " (error " + std::to_string(code) + ")";
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        error = std::string("cannot save the speech text rules: ") + e.what();
        return false;
    }
}

LexiconCache::LexiconCache(std::wstring path) : path_(std::move(path)) {}

const TextRules& LexiconCache::current(std::string& problem) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    unsigned long long stamp = 0;   // the file's last-write time; 0: no file
    if (GetFileAttributesExW(path_.c_str(), GetFileExInfoStandard, &data) && !(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        stamp = (static_cast<unsigned long long>(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
    if (loaded_ && stamp == last_write_) return rules_;
    TextRules fresh;
    std::string error;
    bool opened = true;
    if (stamp == 0 || load_rules(path_, fresh, error, opened)) rules_ = std::move(fresh);   // no file: the defaults
    else if (opened || stamp != last_write_) problem = error;   // a file that stays unreadable is said once
    loaded_ = opened;   // one that could not be read is tried again at the next call
    last_write_ = stamp;
    return rules_;
}

} // namespace kokoro_sapi
