#include "tokenizer.h"
#include <algorithm>
#include <iterator>
#include <utility>
#include "phonemizer.h"

namespace kokoro_sapi::host {

namespace {
struct Entry { char32_t cp; int64_t id; };
constexpr Entry kVocab[] = {
#include "vocab.inc"
};
constexpr size_t kStyleRows = 510;

bool is_clause_token(int64_t id) { return (id >= 1 && id <= 6) || id == 9 || id == 10; }   // ; : , . ! ? — …
} // namespace

int64_t token_id(char32_t cp) {
    const auto it = std::lower_bound(std::begin(kVocab), std::end(kVocab), cp, [](const Entry& e, char32_t c) { return e.cp < c; });
    return it != std::end(kVocab) && it->cp == cp ? it->id : 0;
}

size_t vocabulary_size() { return std::size(kVocab); }

std::vector<int64_t> tokenize(std::string_view phonemes) {
    std::vector<int64_t> ids;
    bool pending_space = false;
    for (const char32_t cp : phonemizer::to_u32(phonemes)) {
        if (phonemizer::is_py_space(cp)) {
            pending_space = !ids.empty();
            continue;
        }
        const int64_t id = token_id(cp);
        if (id == 0) continue;
        if (pending_space) ids.push_back(kSpaceToken);
        pending_space = false;
        ids.push_back(id);
    }
    return ids;
}

std::vector<int64_t> with_pads(const std::vector<int64_t>& ids) {
    std::vector<int64_t> out;
    out.reserve(ids.size() + 2);
    out.push_back(kPadToken);
    out.insert(out.end(), ids.begin(), ids.end());
    out.push_back(kPadToken);
    return out;
}

bool is_pause_token(int64_t id) { return (id >= 1 && id <= 6) || (id >= 9 && id <= 16); }

std::vector<std::vector<int64_t>> split_tokens(const std::vector<int64_t>& ids, size_t max_tokens) {
    max_tokens = std::max<size_t>(max_tokens, 1);
    std::vector<std::vector<int64_t>> out;
    size_t at = 0;
    while (at < ids.size()) {
        while (at < ids.size() && ids[at] == kSpaceToken) ++at;   // no piece starts with a space
        if (at >= ids.size()) break;
        size_t end = ids.size();
        if (end - at > max_tokens) {
            const size_t limit = at + max_tokens;      // the piece is [at, cut)
            const size_t floor = at + max_tokens / 2;  // a cut before this would make many short runs
            size_t cut = 0;
            for (size_t i = limit; i > floor && cut == 0; --i) if (is_clause_token(ids[i - 1])) cut = i;
            for (size_t i = limit; i > floor && cut == 0; --i) if (ids[i - 1] == kSpaceToken || (i < ids.size() && ids[i] == kSpaceToken)) cut = i;
            end = cut != 0 ? cut : limit;
        }
        size_t last = end;
        while (last > at && ids[last - 1] == kSpaceToken) --last;   // nor ends with one
        if (last > at) out.emplace_back(ids.begin() + static_cast<std::ptrdiff_t>(at), ids.begin() + static_cast<std::ptrdiff_t>(last));
        at = end;
    }
    return out;
}

size_t style_row(size_t tokens) { return tokens == 0 ? 0 : std::min(tokens - 1, kStyleRows - 1); }

} // namespace kokoro_sapi::host
