// The Kokoro backend's parts against the reference fixtures (tests/fixtures/g2p, made with kokoro 0.9.4, misaki 0.9.4,
// phonemizer-fork 3.3.2 and eSpeak NG 1.52.0), then the backend itself on the real model. Usage:
//   kokoro_test [--model-dir <dir>] [--espeak-data <dir>] [doctest options]
// The defaults are the build's own: build/model (python build.py build lays it out) and
// third_party/espeak-ng/espeak-ng-data (python build.py espeak).
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest.h>
#include <windows.h>
#include <bcrypt.h>
#include <evntrace.h>
#include <evntcons.h>
#include <psapi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <json.hpp>
#include "audio_trim.h"
#include "espeak_files.h"
#include "espeak_g2p.h"
#include "g2p.h"
#include "g2p_en.h"
#include "kokoro_model.h"
#include "paths.h"
#include "phonemizer.h"
#include "protocol.h"
#include "speak_plan.h"
#include "synth_backend.h"
#include "synth_tuning.h"
#include "text_rules.h"
#include "tokenizer.h"
#include "utf.h"
#include "voice_catalogue.h"
#include "voice_store.h"

using namespace kokoro_sapi;
using namespace kokoro_sapi::host;
using nlohmann::json;
namespace ph = kokoro_sapi::host::phonemizer;

namespace {
std::wstring g_model_dir = TEST_REPO_ROOT L"\\build\\model";
std::wstring g_espeak_data = TEST_REPO_ROOT L"\\third_party\\espeak-ng\\espeak-ng-data";
const std::wstring kFixtures = TEST_REPO_ROOT L"\\tests\\fixtures\\g2p";
const char* const kOtherLanguages[] = {"es", "fr-fr", "it", "pt-br", "hi"};

json load_fixture(const std::string& name) {
    std::ifstream f(join_path(kFixtures, to_utf16(name) + L".json"), std::ios::binary);
    REQUIRE_MESSAGE(f.good(), "cannot open fixture " << name);
    std::stringstream ss;
    ss << f.rdbuf();
    return json::parse(ss.str());
}

std::vector<int64_t> ids_of(const json& a) {
    std::vector<int64_t> out;
    for (const auto& v : a) out.push_back(v.get<int64_t>());
    return out;
}

void require_espeak() {
    std::string error;
    REQUIRE_MESSAGE(espeak_initialize(g_espeak_data, error), error);
}
} // namespace

TEST_CASE("the vocabulary is config.json's") {
    CHECK(vocabulary_size() == 114);
    CHECK(token_id(U' ') == 16);
    CHECK(token_id(U'\u0303') == 17);   // the combining tilde is a token of its own
    CHECK(token_id(U'ˈ') == 156);
    CHECK(token_id(U'ᵻ') == 177);
    CHECK(token_id(U'¿') == 0);          // not in the vocabulary: dropped
    CHECK(token_id(U'Z') == 0);
}

TEST_CASE("tokenize: whitespace runs, unknown symbols, pads") {
    CHECK(tokenize("") == std::vector<int64_t>{});
    CHECK(tokenize("  a \t\n b  ") == std::vector<int64_t>{43, 16, 44});
    CHECK(tokenize("¿a?") == std::vector<int64_t>{43, 6});
    CHECK(tokenize("ɐ\u0303") == std::vector<int64_t>{70, 17});
    CHECK(with_pads({43, 44}) == std::vector<int64_t>{0, 43, 44, 0});
    const std::vector<int64_t> pauses = tokenize(". , !");
    CHECK(pauses.size() == 5);
    CHECK(std::all_of(pauses.begin(), pauses.end(), is_pause_token));
}

TEST_CASE("tokenize gives every fixture's token ids") {
    for (const char* name : {"es", "fr-fr", "it", "pt-br", "hi", "en-us", "en-gb"}) {
        const json fx = load_fixture(name);
        size_t same = 0;
        for (const auto& s : fx) {
            const bool ok = tokenize(s["phonemes"].get<std::string>()) == ids_of(s["token_ids"]);
            if (!ok) MESSAGE(name << " " << s["id"].get<std::string>() << ": token ids differ");
            same += ok;
        }
        std::printf("  tokenizer %-6s %zu/%zu\n", name, same, fx.size());
        CHECK(same == fx.size());
    }
    const json oov = load_fixture("en-oov-words");
    for (const auto& w : oov) {
        for (const char* l : {"en-us", "en-gb"}) {
            CHECK(tokenize(w[l]["fallback_phonemes"].get<std::string>()) == ids_of(w[l]["fallback_token_ids"]));
        }
    }
}

TEST_CASE("split_tokens: short texts stay whole, long ones are cut at punctuation, then a space") {
    std::vector<int64_t> ids(20, 43);
    CHECK(split_tokens(ids, 510).size() == 1);
    // 10 a's, a comma, 10 a's: with at most 15 the cut follows the comma
    std::vector<int64_t> clause(10, 43);
    clause.push_back(3);
    clause.push_back(16);
    clause.insert(clause.end(), 10, 44);
    auto pieces = split_tokens(clause, 15);
    REQUIRE(pieces.size() == 2);
    CHECK(pieces[0].size() == 11);
    CHECK(pieces[0].back() == 3);
    CHECK(pieces[1] == std::vector<int64_t>(10, 44));
    // words of 4 letters and spaces only: cut at a space, no piece starts or ends with one
    std::vector<int64_t> words;
    for (int i = 0; i < 30; ++i) { words.insert(words.end(), 4, 43); words.push_back(16); }
    pieces = split_tokens(words, 12);
    size_t letters = 0;
    for (const auto& p : pieces) {
        CHECK(p.size() <= 12);
        CHECK(p.front() != 16);
        CHECK(p.back() != 16);
        letters += static_cast<size_t>(std::count(p.begin(), p.end(), 43));
    }
    CHECK(letters == 120);
    // no space at all: hard cuts at the maximum
    pieces = split_tokens(std::vector<int64_t>(25, 43), 10);
    REQUIRE(pieces.size() == 3);
    CHECK(pieces[2].size() == 5);
}

TEST_CASE("the style row is clamp(tokens - 1, 0, 509)") {
    CHECK(style_row(0) == 0);
    CHECK(style_row(1) == 0);
    CHECK(style_row(2) == 1);
    CHECK(style_row(510) == 509);
    CHECK(style_row(600) == 509);
    VoiceStore store(join_path(g_model_dir, kVoicesFolderName));
    std::string error;
    const float* row = store.style(L"af_heart", 40, error);
    REQUIRE_MESSAGE(row != nullptr, error);
    // The file's row 39 (float32 [510, 1, 256]) byte for byte
    std::ifstream f(join_path(join_path(g_model_dir, kVoicesFolderName), L"af_heart.bin"), std::ios::binary);
    std::vector<float> file(kStyleTableRows * kStyleDim);
    f.read(reinterpret_cast<char*>(file.data()), static_cast<std::streamsize>(file.size() * sizeof(float)));
    REQUIRE(f.good());
    CHECK(std::equal(row, row + kStyleDim, file.data() + 39 * kStyleDim));
    CHECK(store.style(L"AF_HEART", 1, error) == row - 39 * kStyleDim);   // cached, any case
    CHECK(store.loaded() == 1);
    CHECK(store.style(L"xx_nobody", 1, error) == nullptr);
    CHECK(!error.empty());
}

TEST_CASE("phonemizer: punctuation kept out of eSpeak and put back") {
    std::vector<std::string> seen;
    const auto fake = [&](const std::string& chunk) { seen.push_back(chunk); return "<" + chunk + ">"; };
    const auto run = [&](const std::u32string& text) {
        seen.clear();
        const auto r = ph::phonemize(text, ph::LanguageSwitch::remove_flags, fake);
        return r ? ph::to_utf8(ph::py_strip(*r)) : std::string("(none)");
    };
    CHECK(run(U"Hello, world!") == "<Hello>, <world>!");
    CHECK(seen == std::vector<std::string>{"Hello", "world"});
    CHECK(run(U"¿Qué tal?") == "¿<Qué tal>?");
    CHECK(run(U"—¿Vienes? —preguntó.") == "—¿<Vienes>? —<preguntó>.");
    CHECK(run(U"...") == "...");
    CHECK(run(U"") == "(none)");
    CHECK(run(U"plain words") == "<plain words>");
    CHECK(run(U"a  ,  b") == "<a>  ,  <b>");
    // the line post-processing: ties, language flags, spaces
    CHECK(ph::to_utf8(ph::postprocess_line(U" (en)hˈɛlo\u0361ʊ(es) bwˈenos ", ph::LanguageSwitch::remove_flags)) == "hˈɛlo^ʊ bwˈenos ");
    CHECK(ph::to_utf8(ph::postprocess_line(U"(en)x(es)", ph::LanguageSwitch::keep_flags)) == "(en)x(es) ");
    CHECK(ph::postprocess_line(U"   ", ph::LanguageSwitch::keep_flags).empty());
}

TEST_CASE("misaki's EspeakG2P mapping turns every fixture's recorded eSpeak output into its phonemes") {
    for (const char* name : kOtherLanguages) {
        const json fx = load_fixture(name);
        size_t mapped = 0, inputs = 0;
        for (const auto& s : fx) {
            const auto& c = s["chunks"][0];
            const std::string got = ph::to_utf8(ph::misaki_g2p_output(ph::to_u32(c["espeak_raw"].get<std::string>())));
            const bool ok = got == c["phonemes"].get<std::string>();
            if (!ok) MESSAGE(name << " " << s["id"].get<std::string>() << ": " << got << " != " << c["phonemes"].get<std::string>());
            mapped += ok;
            inputs += ph::to_utf8(ph::misaki_g2p_input(ph::to_u32(c["graphemes"].get<std::string>()))) == c["espeak_input"].get<std::string>();
        }
        std::printf("  mapping   %-6s %zu/%zu (espeak input %zu/%zu)\n", name, mapped, fx.size(), inputs, fx.size());
        CHECK(mapped == fx.size());
        CHECK(inputs == fx.size());
    }
}

TEST_CASE("misaki's EspeakFallback mapping turns every OOV word's recorded eSpeak output into its phonemes") {
    const json oov = load_fixture("en-oov-words");
    size_t same = 0, total = 0;
    for (const auto& w : oov) {
        for (const char* l : {"en-us", "en-gb"}) {
            const std::string got =
                ph::to_utf8(ph::misaki_fallback_output(ph::to_u32(w[l]["espeak_raw"].get<std::string>()), std::string(l) == "en-gb"));
            const bool ok = got == w[l]["fallback_phonemes"].get<std::string>();
            if (!ok) MESSAGE(w["word"].get<std::string>() << " " << l << ": " << got);
            same += ok;
            ++total;
        }
    }
    std::printf("  fallback mapping %zu/%zu\n", same, total);
    CHECK(same == total);
}

// Fixture sentences whose end-to-end result differs from the reference because this eSpeak NG (the pinned commit
// 212928b, 1.52.0.1) phonemizes them differently from the reference's eSpeak NG 1.52.0: id -> why. Every other
// sentence must match exactly. Each entry was diagnosed by comparing the raw eSpeak output (espeak_raw) of both.
const std::map<std::string, std::string> kKnownEspeakDifferences = {
};

TEST_CASE("end to end: the linked eSpeak NG gives the fixtures' phonemes") {
    require_espeak();
    size_t total = 0, same_all = 0;
    for (const char* name : kOtherLanguages) {
        const json fx = load_fixture(name);
        size_t same = 0, raw_same = 0;
        for (const auto& s : fx) {
            const std::string id = s["id"].get<std::string>();
            const auto& c = s["chunks"][0];
            std::string got, raw, error;
            REQUIRE_MESSAGE(espeak_g2p(c["graphemes"].get<std::string>(), name, got, error), error);
            REQUIRE_MESSAGE(espeak_phonemize(c["espeak_input"].get<std::string>(), name, true, raw, error), error);
            const bool ok = got == c["phonemes"].get<std::string>();
            const bool raw_ok = raw == c["espeak_raw"].get<std::string>();
            same += ok;
            raw_same += raw_ok;
            if (!ok) {
                const bool known = kKnownEspeakDifferences.count(id) != 0;
                std::printf("  %s %s: %s\n    text      %s\n    expected  %s\n    got       %s\n    raw exp.  %s\n    raw got   %s\n",
                            known ? "known" : "MISMATCH", id.c_str(), known ? kKnownEspeakDifferences.at(id).c_str() : "",
                            s["text"].get<std::string>().c_str(), c["phonemes"].get<std::string>().c_str(), got.c_str(),
                            c["espeak_raw"].get<std::string>().c_str(), raw.c_str());
                CHECK_MESSAGE(known, id << " differs from the reference");
            }
        }
        std::printf("  end to end %-6s %zu/%zu (raw eSpeak output %zu/%zu)\n", name, same, fx.size(), raw_same, fx.size());
        total += fx.size();
        same_all += same;
    }
    std::printf("  end to end, all five languages: %zu/%zu (%.1f %%)\n", same_all, total, 100.0 * same_all / total);
}

TEST_CASE("end to end: the eSpeak fallback for out-of-vocabulary English words") {
    require_espeak();
    const json oov = load_fixture("en-oov-words");
    size_t same = 0, total = 0;
    for (const auto& w : oov) {
        for (const char* l : {"en-us", "en-gb"}) {
            const std::string word = w["word"].get<std::string>();
            const std::string got = espeak_word_fallback(word, std::string(l) == "en-gb");
            const bool ok = got == w[l]["fallback_phonemes"].get<std::string>();
            if (!ok) {
                std::string raw, error;
                espeak_phonemize(word, l, false, raw, error);
                std::printf("  MISMATCH %s %s: expected %s, got %s (raw expected %s, got %s)\n", word.c_str(), l,
                            w[l]["fallback_phonemes"].get<std::string>().c_str(), got.c_str(),
                            w[l]["espeak_raw"].get<std::string>().c_str(), raw.c_str());
            }
            same += ok;
            ++total;
        }
    }
    std::printf("  OOV fallback end to end %zu/%zu\n", same, total);
    CHECK(same == total);
}

// eSpeak NG takes prefixes off a word one after the other and writes past a buffer on the stack when there are too many
// of them, which ended the host (0xC0000409): espeak_g2p.cpp gives it no word that long.
TEST_CASE("a word made of many prefixes does not overrun eSpeak NG's buffers") {
    require_espeak();
    for (const char* unit : {"s'", "nvda", "radio", "anti", "bio"}) {
        std::string word;
        while (word.size() < 400) word += unit;
        std::string phonemes, error;
        for (const char* language : kOtherLanguages) {
            REQUIRE_MESSAGE(espeak_g2p(word, language, phonemes, error), error);
            CHECK_FALSE(phonemes.empty());
        }
        for (const bool british : {false, true}) CHECK_FALSE(espeak_word_fallback(word, british).empty());
    }
}

// Their dictionary replacement ends in a language switch without its number: eSpeak NG read on past the end (patch 0003).
TEST_CASE("emoji whose replacement ends in a language switch") {
    require_espeak();
    std::string got, rest, error;
    CHECK(espeak_g2p("\u261d, \u2626", "hi", got, error));   // an access violation
    REQUIRE(espeak_g2p("merci beaucoup", "fr-fr", rest, error));
    REQUIRE(!rest.empty());
    REQUIRE(espeak_g2p("Cool \U0001F192 merci beaucoup", "fr-fr", got, error));
    CAPTURE(got);
    CHECK(got.ends_with(rest));
}

// Each change of language left a copy of the voice in a queue that only eSpeak NG's unused wave generator empties (patch 0004).
TEST_CASE("changing the language leaks no memory") {
    require_espeak();
    const auto blocks = [] {
        size_t n = 0;
        PROCESS_HEAP_ENTRY e{};
        const HANDLE heap = GetProcessHeap();
        HeapLock(heap);
        while (HeapWalk(heap, &e)) n += (e.wFlags & PROCESS_HEAP_ENTRY_BUSY) != 0;
        HeapUnlock(heap);
        return static_cast<long long>(n);
    };
    const auto round = [] {
        std::string got, error;
        for (const char* language : kOtherLanguages) REQUIRE_MESSAGE(espeak_g2p("a", language, got, error), error);
    };
    for (int i = 0; i < 5; ++i) round();   // what is allocated once
    const long long before = blocks();
    for (int i = 0; i < 100; ++i) round();
    const long long grown = blocks() - before;
    CAPTURE(grown);
    CHECK(grown < 50);   // 500 changes
}

// To eSpeak NG U+0000 ends a text and U+0001 starts a command: "B1" had it name every punctuation mark of every later text.
TEST_CASE("control characters in a text are no commands to eSpeak NG") {
    require_espeak();
    const std::string plain = "hola mundo - amigo";
    for (const char* language : kOtherLanguages) {
        std::string expected, got, error;
        REQUIRE_MESSAGE(espeak_g2p(plain, language, expected, error), error);
        REQUIRE(espeak_g2p(std::string("hola\0mundo - amigo", 18), language, got, error));
        CHECK(got == expected);
        REQUIRE(espeak_g2p("uno \x01" "B1 dos", language, got, error));
        REQUIRE(espeak_g2p("[\x02" "hola]] \x1B", language, got, error));
        REQUIRE(espeak_g2p(plain, language, got, error));
        CHECK(got == expected);
    }
}

TEST_CASE("for information: English sentences through eSpeak alone (the path without the lexicons)") {
    require_espeak();
    for (const char* name : {"en-us", "en-gb"}) {
        const json fx = load_fixture(name);
        size_t same = 0, n = 0;
        for (const auto& s : fx) {
            if (s["digits"].get<bool>()) continue;
            std::string got, error;
            REQUIRE(espeak_english_g2p(s["text"].get<std::string>(), std::string(name) == "en-gb", got, error));
            same += got == s["phonemes"].get<std::string>();
            ++n;
        }
        std::printf("  English through eSpeak alone, %s: %zu/%zu sentences identical to misaki's\n", name, same, n);
    }
}

// ---- English: the host's text-to-phoneme path (g2p.h: misaki's lexicons, the linked eSpeak NG for unknown words) ----

namespace {
const VoiceCatalogue& catalogue() {
    static const VoiceCatalogue c = [] {
        VoiceCatalogue out;
        std::string error;
        REQUIRE_MESSAGE(load_voice_catalogue(catalogue_path(g_model_dir), out, error), error);
        return out;
    }();
    return c;
}
VoiceInfo voice_info(const char* id) {
    const VoiceInfo* v = catalogue().find(to_utf16(id));
    REQUIRE(v != nullptr);
    return *v;
}
// The host's G2P on the real lexicons of <model dir>\lexicon, both dialects loaded.
G2P& english_g2p() {
    static G2P g;
    static const bool loaded = [] {
        require_espeak();
        g.load(join_path(g_model_dir, kLexiconFolderName), false);
        REQUIRE_MESSAGE(g.lexicon_ready(false), g.describe());
        REQUIRE_MESSAGE(g.lexicon_ready(true), g.describe());
        return true;
    }();
    (void)loaded;
    return g;
}
std::string joined(const std::vector<std::string>& chunks) {
    std::string out;
    for (const std::string& c : chunks) out += (out.empty() ? "" : " ") + c;
    return out;
}
} // namespace

// Fixture sentences (id, dialect) whose phonemes through the linked eSpeak NG differ from those through the
// reference's recorded eSpeak NG 1.52.0 answers (g2p_en_test's fake fallback), because this eSpeak NG (the pinned commit
// 212928b with patches/espeak-ng) phonemizes an out-of-vocabulary word differently: id -> the word and why. Each was
// diagnosed from the word's two answers, which the test prints. Any other difference is a bug.
const std::map<std::string, std::string> kKnownEnglishFallbackDifferences = {
};

TEST_CASE("end to end: English sentences through the lexicons and the linked eSpeak NG") {
    G2P& g = english_g2p();
    // The same pipeline with the fallback answered from the reference's recorded eSpeak output (en-oracle-fixtures'
    // fallback map, the fixtures' fallback_calls, en-oov-words.json, first answer kept), as g2p_en_test's fake fallback
    // answers it for these sentences: a difference to the real run can only come from eSpeak NG.
    std::map<std::string, std::string> recorded[2];
    const json oov = load_fixture("en-oov-words");
    const json oracle = load_fixture("en-oracle-fixtures");
    for (const char* name : {"en-us", "en-gb"}) {
        const int d = std::string(name) == "en-gb";
        for (const auto& [k, v] : oracle["fallback"][name].items())
            if (v.is_string()) recorded[d].emplace(k, v.get<std::string>());
        for (const auto& s : load_fixture(name))
            for (const auto& c : s["fallback_calls"])
                if (c["phonemes"].is_string()) recorded[d].emplace(c["text"].get<std::string>(), c["phonemes"].get<std::string>());
        for (const auto& w : oov)
            if (w[name]["fallback_phonemes"].is_string())
                recorded[d].emplace(w["word"].get<std::string>(), w[name]["fallback_phonemes"].get<std::string>());
    }
    g2p_en::EnglishG2P fake;
    std::string error;
    REQUIRE_MESSAGE(fake.load(join_path(g_model_dir, kLexiconFolderName), error, g2p_en::EnglishG2P::Preload::both), error);
    std::set<std::string> asked;   // the words the real run sent to eSpeak NG, for the diagnosis
    const g2p_en::WordFallback fake_fb = [&](std::string_view w, bool british) -> std::string {
        const auto it = recorded[british].find(std::string(w));
        return it == recorded[british].end() ? std::string() : it->second;
    };
    const g2p_en::WordFallback logging_fb = [&](std::string_view w, bool british) {
        asked.insert(std::string(w));
        return espeak_word_fallback(w, british);
    };
    size_t unexplained = 0;
    for (const char* name : {"en-us", "en-gb"}) {
        const bool british = std::string(name) == "en-gb";
        const VoiceInfo voice = voice_info(british ? "bf_emma" : "af_heart");
        size_t n[2] = {}, same[2] = {}, fake_same[2] = {};
        for (const auto& s : load_fixture(name)) {
            const std::string id = s["id"].get<std::string>(), text = s["text"].get<std::string>();
            const std::string expected = s["phonemes"].get<std::string>();
            const int digits = s["digits"].get<bool>();
            std::vector<std::string> chunks;
            REQUIRE_MESSAGE(g.phonemes(voice, text, chunks, error), error);
            const std::string real = joined(chunks);
            const std::string with_fake = fake.phonemize(text, british, fake_fb);
            ++n[digits];
            same[digits] += real == expected;
            fake_same[digits] += with_fake == expected;
            if (real == with_fake) continue;
            asked.clear();
            CHECK(fake.phonemize(text, british, logging_fb) == real);   // the backend's path is this pipeline
            const std::string key = id + " " + name;
            const bool known = kKnownEnglishFallbackDifferences.count(key) != 0;
            unexplained += !known;
            std::printf("  %s %s: %s\n    text      %s\n    reference %s\n    recorded  %s\n    real      %s\n",
                        known ? "known" : "DIFFERENCE", key.c_str(), known ? kKnownEnglishFallbackDifferences.at(key).c_str() : "",
                        text.c_str(), expected.c_str(), with_fake.c_str(), real.c_str());
            for (const std::string& w : asked) {
                const auto it = recorded[british].find(w);
                const std::string now = espeak_word_fallback(w, british);
                if (it == recorded[british].end() || it->second != now)
                    std::printf("    eSpeak word '%s': recorded %s, now %s\n", w.c_str(),
                                it == recorded[british].end() ? "(none)" : it->second.c_str(), now.c_str());
            }
        }
        for (int d = 0; d < 2; ++d) {
            std::printf("  English end to end %s%s: %zu/%zu sentences exact (%.1f %%); with the recorded eSpeak answers %zu/%zu (%.1f %%)\n",
                        name, d ? " digits" : "", same[d], n[d], 100.0 * same[d] / n[d], fake_same[d], n[d],
                        100.0 * fake_same[d] / n[d]);
        }
        // Floors a little under what this was written with (see the report printed above).
        CHECK(100.0 * same[0] / n[0] >= 94.0);
        CHECK(100.0 * same[1] / n[1] >= 93.0);
    }
    CHECK_MESSAGE(unexplained == 0, "differences from the recorded eSpeak answers that kKnownEnglishFallbackDifferences does not explain");
}

// The larger sentence sets g2p_en_test checks with recorded eSpeak answers (en-oracle-corpus.json, en-oracle-heldout.json),
// here through the linked eSpeak NG: how many sentences come out differently because of it. For information, with a
// generous floor: the words concerned are printed.
TEST_CASE("for information: the oracle corpora through the linked eSpeak NG") {
    G2P& g = english_g2p();
    g2p_en::EnglishG2P fake;
    std::string error;
    REQUIRE_MESSAGE(fake.load(join_path(g_model_dir, kLexiconFolderName), error, g2p_en::EnglishG2P::Preload::both), error);
    for (const char* set : {"en-oracle-corpus", "en-oracle-heldout"}) {
        const json fx = load_fixture(set);
        std::map<std::string, std::string> recorded[2];
        for (int d = 0; d < 2; ++d)
            for (const auto& [k, v] : fx["fallback"][d ? "en-gb" : "en-us"].items())
                if (v.is_string()) recorded[d].emplace(k, v.get<std::string>());
        std::map<std::string, std::pair<std::string, std::string>> words;   // "us:word" -> recorded, now
        size_t n = 0, same = 0, fake_same = 0, differ = 0;
        for (const auto& s : fx["sentences"]) {
            for (int d = 0; d < 2; ++d) {
                const std::string text = s["text"].get<std::string>(), expected = s[d ? "en-gb" : "en-us"].get<std::string>();
                std::vector<std::string> chunks;
                REQUIRE(g.phonemes(voice_info(d ? "bf_emma" : "af_heart"), text, chunks, error));
                const std::string real = joined(chunks);
                std::set<std::string> asked;
                const std::string with_fake = fake.phonemize(text, d == 1, [&](std::string_view w, bool british) -> std::string {
                    asked.insert(std::string(w));
                    const auto it = recorded[british].find(std::string(w));
                    return it == recorded[british].end() ? std::string() : it->second;
                });
                ++n;
                same += real == expected;
                fake_same += with_fake == expected;
                if (real == with_fake) continue;
                ++differ;
                for (const std::string& w : asked) {
                    const auto it = recorded[d].find(w);
                    const std::string was = it == recorded[d].end() ? "(none)" : it->second, now = espeak_word_fallback(w, d == 1);
                    if (was != now) words[(d ? "gb:" : "us:") + w] = {was, now};
                }
            }
        }
        std::printf("  %s, both dialects: %zu/%zu exact (%.1f %%) through the linked eSpeak NG, %zu/%zu (%.1f %%) with the "
                    "recorded answers; %zu sentences differ between the two, through %zu words:\n",
                    set, same, n, 100.0 * same / n, fake_same, n, 100.0 * fake_same / n, differ, words.size());
        for (const auto& [w, v] : words) std::printf("    %s: recorded %s, now %s\n", w.c_str(), v.first.c_str(), v.second.c_str());
        CHECK(100.0 * same / n >= 94.0);
    }
}

TEST_CASE("English without lexicons falls back to eSpeak NG alone, and says so") {
    require_espeak();
    G2P g;
    g.load(L"Z:\\no\\such\\folder", false);
    CHECK(!g.lexicon_ready(false));
    CHECK(!g.lexicon_ready(true));
    CHECK(g.describe().find("eSpeak NG only") != std::string::npos);
    std::vector<std::string> chunks;
    std::string error, alone;
    REQUIRE(g.phonemes(voice_info("af_heart"), "Hello there, world.", chunks, error));
    REQUIRE(chunks.size() == 1);
    REQUIRE(espeak_english_g2p("Hello there, world.", false, alone, error));
    CHECK(chunks[0] == alone);
}

TEST_CASE("trim_silence keeps the sound and a margin") {
    std::vector<float> a(24000, 0.0f);
    CHECK(trim_silence(a.data(), a.size()) == std::pair<size_t, size_t>{0, 0});
    for (size_t i = 6000; i < 12000; ++i) a[i] = 0.2f * std::sin(static_cast<float>(i) * 0.1f);
    const auto [b, e] = trim_silence(a.data(), a.size());
    CHECK(b == 6000 - kTrimLeadKeep);
    CHECK(e == 12000 + kTrimTailKeep);
    a[100] = 0.004f;   // under the threshold: still silence
    CHECK(trim_silence(a.data(), a.size()).first == 6000 - kTrimLeadKeep);
    a[100] = 0.006f;
    CHECK(trim_silence(a.data(), a.size()).first == 0);
}

// ---- the backend on the real model ----

namespace {
struct Rendered {
    uint32_t status = 0;
    std::string error;
    std::vector<int16_t> pcm;
    double ms = 0;
};

ISynthBackend& backend() {
    static std::unique_ptr<ISynthBackend> b = [] {
        auto p = make_kokoro_backend();
        std::string error;
        const auto t0 = std::chrono::steady_clock::now();
        const int threads = choose_synth_threads(0, 0, performance_core_count(), logical_processor_count()).count;
        const bool ok = p->load(BackendPaths{g_model_dir, g_espeak_data}, synth_tuning(threads), error);
        std::printf("  backend load: %s in %.0f ms (%s)\n", ok ? "ok" : error.c_str(),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), p->name());
        REQUIRE_MESSAGE(ok, error);
        return p;
    }();
    return *b;
}

Rendered render(const std::string& voice, const std::string& text, float speed = 1.0f) {
    Rendered r;
    const auto t0 = std::chrono::steady_clock::now();
    r.status = backend().synthesize(voice, text, speed, [] { return false; },
                                    [&](std::vector<int16_t>&& pcm) { r.pcm.insert(r.pcm.end(), pcm.begin(), pcm.end()); }, r.error);
    r.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return r;
}

size_t code_points(const std::string& s) {
    size_t n = 0;
    for (const unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}
} // namespace

TEST_CASE("one sentence per language through the backend: audio of plausible length") {
    const std::pair<const char*, const char*> cases[] = {
        {"af_heart", "The quick brown fox jumps over the lazy dog."},
        {"bf_emma", "The quick brown fox jumps over the lazy dog."},
        {"ef_dora", "El veloz zorro marrón salta sobre el perro perezoso."},
        {"ff_siwis", "Le vif renard brun saute par-dessus le chien paresseux."},
        {"if_sara", "La volpe veloce salta sopra il cane pigro."},
        {"pf_dora", "A rápida raposa marrom pula sobre o cão preguiçoso."},
        {"hf_alpha", "तेज़ भूरी लोमड़ी आलसी कुत्ते के ऊपर कूदती है।"},
    };
    for (const auto& [voice, text] : cases) {
        const Rendered r = render(voice, text);
        REQUIRE_MESSAGE(r.status == proto::kDoneOk, voice << ": " << r.error);
        int peak = 0;
        double energy = 0;
        for (int16_t s : r.pcm) { peak = std::max(peak, std::abs(static_cast<int>(s))); energy += static_cast<double>(s) * s; }
        const double seconds = static_cast<double>(r.pcm.size()) / proto::kOutputSampleRate;
        const double rms = r.pcm.empty() ? 0 : std::sqrt(energy / static_cast<double>(r.pcm.size())) / 32768.0;
        const double per_char = seconds / static_cast<double>(code_points(text));
        std::printf("  %-9s %.2f s of audio in %.0f ms, peak %d, rms %.3f, %.3f s per character\n", voice, seconds, r.ms, peak, rms, per_char);
        CHECK(peak > 3000);
        CHECK(rms > 0.01);
        CHECK(per_char >= 0.03);
        CHECK(per_char <= 0.25);
    }
}

TEST_CASE("the backend: unknown voice, empty and punctuation-only text, speed") {
    Rendered r = render("xx_nobody", "Hello.");
    CHECK(r.status == proto::kDoneError);
    CHECK(!r.error.empty());
    for (const char* text : {"", "   ", "...", "?!", " , ; "}) {
        r = render("af_heart", text);
        CHECK(r.status == proto::kDoneOk);
        CHECK(r.pcm.empty());
    }
    const Rendered normal = render("af_heart", "This sentence is spoken at two speeds.");
    const Rendered fast = render("af_heart", "This sentence is spoken at two speeds.", 2.0f);
    REQUIRE(normal.status == proto::kDoneOk);
    REQUIRE(fast.status == proto::kDoneOk);
    const double ratio = static_cast<double>(fast.pcm.size()) / static_cast<double>(normal.pcm.size());
    std::printf("  speed 2.0: %.2f of the samples at 1.0\n", ratio);
    CHECK(ratio > 0.4);
    CHECK(ratio < 0.7);
}

TEST_CASE("a text of more than 510 tokens runs as several inferences") {
    std::string text;
    for (int i = 0; i < 12; ++i) text += "This is one of many sentences in a paragraph that is far too long for a single run of the model. ";
    std::string error;
    std::vector<std::string> chunks;
    REQUIRE(english_g2p().phonemes(voice_info("af_heart"), text, chunks, error));
    size_t tokens = 0;
    for (const std::string& c : chunks) {
        CHECK(tokenize(c).size() <= kMaxPhonemeTokens);
        tokens += tokenize(c).size();
    }
    std::printf("  %zu characters, %zu tokens, %zu chunks\n", text.size(), tokens, chunks.size());
    CHECK(tokens > kMaxPhonemeTokens);
    CHECK(chunks.size() >= 2);
    const Rendered r = render("af_heart", text);
    REQUIRE_MESSAGE(r.status == proto::kDoneOk, r.error);
    const double seconds = static_cast<double>(r.pcm.size()) / proto::kOutputSampleRate;
    std::printf("  %.1f s of audio in %.0f ms\n", seconds, r.ms);
    CHECK(seconds / static_cast<double>(code_points(text)) >= 0.03);
}

TEST_CASE("ranges of years and of thousands are read as two numbers") {
    std::string error;
    const auto said = [&](const std::wstring& text) {
        std::vector<std::string> chunks;
        REQUIRE_MESSAGE(english_g2p().phonemes(voice_info("af_heart"), to_utf8(rewrite_numbers(text, NumberStyle::g2p)), chunks, error), error);
        std::string all;
        for (const std::string& c : chunks) all += c;
        std::printf("  %ls: %s\n", text.c_str(), all.c_str());
        return all;
    };
    CHECK(said(L"the war of 1914-1918 ended") == said(L"the war of nineteen fourteen - nineteen eighteen ended"));
    CHECK(said(L"the war of 1914-18 ended") == said(L"the war of nineteen fourteen - eighteen ended"));
    CHECK(said(L"about 1,000-2,000 people") == said(L"about one thousand - two thousand people"));
}

// "a, ., b": a mark that stands alone is a pause to Kokoro, and a symbol its G2P does not know is dropped.
TEST_CASE("spelled out, every punctuation mark is heard: by its name exactly where the voice alone is silent") {
    std::string error;
    const auto phonemes = [&](const VoiceInfo& voice, const std::wstring& text) {
        std::vector<std::string> chunks;
        REQUIRE_MESSAGE(english_g2p().phonemes(voice, to_utf8(text), chunks, error), error);
        return joined(chunks);
    };
    const auto heard = [](const std::string& ps) {
        const std::vector<int64_t> ids = tokenize(ps);
        return !std::all_of(ids.begin(), ids.end(), is_pause_token);
    };
    const std::wstring ascii = L".,;:?!()[]{}-_#\"'/\\*+=<>~^|`@&%$";
    const std::wstring marks = ascii + L"\u2026\u2013\u2014\u201C\u201D\u2018\u2019\u00AB\u00BB\u00BF\u00A1\u2022\u00B7\u00A7\u00B0\u00A9\u00AE"
                                       L"\u2122\u00A3\u20AC\u00A5\u00A2\u00D7\u00F7\u00B1";
    std::vector<VoiceInfo> voices;
    for (const char* id : {"af_heart", "bf_emma", "ef_dora", "ff_siwis", "if_sara", "pf_dora", "hf_alpha"}) voices.push_back(voice_info(id));
    for (const VoiceInfo& voice : voices) {
        std::printf("  %s:", voice.language.c_str());
        for (const wchar_t mark : marks) {
            const std::wstring c(1, mark);
            SPVTEXTFRAG f{};
            f.State.eAction = SPVA_SpellOut;
            f.State.Volume = 100;
            f.pTextStart = c.c_str();
            f.ulTextLen = 1;
            const std::wstring said = spoken_texts(build_steps(plan_fragments(&f)), TextRules{}, voice.english(), nullptr, voice.language).at(0);
            const std::string alone = phonemes(voice, c), named = phonemes(voice, said);
            CAPTURE(voice.language);
            CAPTURE(to_utf8(c));
            CAPTURE(to_utf8(said));
            CHECK(heard(named));
            CHECK((said == c) == heard(alone));
            if (said != c) std::printf("  %s %s [%s]", to_utf8(c).c_str(), to_utf8(said).c_str(), named.c_str());
        }
        std::printf("\n");
    }
    // An added English voice reads through eSpeak NG alone, which says other marks itself: none may be left silent.
    for (const wchar_t* id : {L"am_tom", L"bf_anna"}) {
        const VoiceInfo voice = added_voice(id, L"x");
        for (const wchar_t mark : marks) {
            const std::wstring c(1, mark);
            SPVTEXTFRAG f{};
            f.State.eAction = SPVA_SpellOut;
            f.State.Volume = 100;
            f.pTextStart = c.c_str();
            f.ulTextLen = 1;
            CAPTURE(to_utf8(c));
            CHECK(heard(phonemes(voice, spoken_texts(build_steps(plan_fragments(&f)), TextRules{}, true, nullptr, voice.language).at(0))));
        }
    }
}

TEST_CASE("punctuation left over after a cut of a long text is not rendered") {
    // Spanish comes as one chunk; this one is cut in its last run of exclamation marks
    std::string error;
    const auto tokens = [&](const std::string& text) {
        std::vector<std::string> chunks;
        REQUIRE_MESSAGE(english_g2p().phonemes(voice_info("ef_dora"), text, chunks, error), error);
        REQUIRE(chunks.size() == 1);
        return tokenize(chunks[0]);
    };
    std::string text = "pan";
    while (tokens(text).size() < 480) text += " pan";
    while (tokens(text).size() < kMaxPhonemeTokens) text += "!";
    const std::string longer = text + "!!!!";
    const auto pieces = split_tokens(tokens(longer));
    REQUIRE(pieces.size() == 2);
    REQUIRE(std::all_of(pieces[1].begin(), pieces[1].end(), is_pause_token));
    const Rendered whole = render("ef_dora", text), cut = render("ef_dora", longer);
    REQUIRE_MESSAGE(whole.status == proto::kDoneOk, whole.error);
    REQUIRE_MESSAGE(cut.status == proto::kDoneOk, cut.error);
    std::printf("  %zu samples, with the rest %zu\n", whole.pcm.size(), cut.pcm.size());
    // The model is not exact to the bit on a busy machine, so the trimmed end can move by a frame of 10 ms (240
    // samples); the noise of a run of its own was 5880.
    const size_t more = std::max(cut.pcm.size(), whole.pcm.size()) - std::min(cut.pcm.size(), whole.pcm.size());
    CHECK(more <= 960);
}

TEST_CASE("cancel ends a long synthesis quickly, and the next one runs") {
    const std::string text =
        "this single sentence goes on and on without any comma or full stop so that the voice model has to render every "
        "word of it in one long inference that takes many times longer than the moment the test waits before it asks the "
        "synthesizer to stop and then measures how quickly the call returns to it and whether the next sentence still works";
    ISynthBackend& b = backend();
    const Rendered full = render("af_heart", text);
    REQUIRE(full.status == proto::kDoneOk);
    std::printf("  uncancelled: %.0f ms\n", full.ms);
    std::atomic<bool> done{false};
    std::atomic<uint32_t> status{99};
    std::chrono::steady_clock::time_point finished;
    std::thread t([&] {
        std::string error;
        status = b.synthesize("af_heart", text, 1.0f, [] { return false; }, [](std::vector<int16_t>&&) {}, error);
        finished = std::chrono::steady_clock::now();
        done = true;
    });
    const auto wait = std::chrono::milliseconds(static_cast<int>(std::min(300.0, full.ms / 3)));
    std::this_thread::sleep_for(wait);
    const auto cancel_at = std::chrono::steady_clock::now();
    b.cancel();
    t.join();
    const double latency = std::chrono::duration<double, std::milli>(finished - cancel_at).count();
    std::printf("  cancelled after %lld ms: returned %.0f ms after the cancel, status %u\n",
                static_cast<long long>(wait.count()), latency, status.load());
    CHECK(status == proto::kDoneCancelled);
    CHECK(latency < 150.0);
    b.reset_cancel();
    const Rendered after = render("af_heart", "Still working.");
    CHECK(after.status == proto::kDoneOk);
    CHECK(!after.pcm.empty());
}

// ---- ONNX Runtime's telemetry ----

namespace {
// The events ONNX Runtime's provider "Microsoft.ML.ONNXRuntime" writes in this process, by name, from start() to stop():
// a trace session of the test's own, into a file. start() is false where Windows does not allow it (it takes an
// administrator, or a member of Performance Log Users).
class RuntimeTrace {
public:
    bool start() {
        name_ = L"kokoro_test_" + std::to_wstring(GetCurrentProcessId());
        file_ = (std::filesystem::temp_directory_path() / (name_ + L".etl")).wstring();
        if (StartTraceW(&session_, name_.c_str(), properties()) != ERROR_SUCCESS) { session_ = 0; return false; }
        // Waits until the provider, if it is registered in this process by now, has been told.
        return EnableTraceEx2(session_, &kProvider, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_VERBOSE, ~0ull, 0, 5000, nullptr) == ERROR_SUCCESS;
    }
    std::map<std::string, int> stop() {
        end();
        EVENT_TRACE_LOGFILEW log{};
        log.LogFileName = file_.data();
        log.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD;
        log.EventRecordCallback = [](EVENT_RECORD* e) { static_cast<RuntimeTrace*>(e->UserContext)->take(*e); };
        log.Context = this;
        TRACEHANDLE trace = OpenTraceW(&log);
        REQUIRE(trace != INVALID_PROCESSTRACE_HANDLE);
        CHECK(ProcessTrace(&trace, 1, nullptr, nullptr) == ERROR_SUCCESS);
        CloseTrace(trace);
        DeleteFileW(file_.c_str());
        return events_;
    }
    ~RuntimeTrace() { end(); }
private:
    static constexpr GUID kProvider{0x3a26b1ff, 0x7484, 0x7484, {0x74, 0x84, 0x15, 0x26, 0x1f, 0x42, 0x61, 0x4d}};
    EVENT_TRACE_PROPERTIES* properties() {
        buffer_.assign(sizeof(EVENT_TRACE_PROPERTIES) + (name_.size() + file_.size() + 2) * sizeof(wchar_t), 0);
        auto* p = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(buffer_.data());
        p->Wnode.BufferSize = static_cast<ULONG>(buffer_.size());
        p->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
        p->Wnode.ClientContext = 1;
        p->LogFileMode = EVENT_TRACE_FILE_MODE_SEQUENTIAL;
        p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
        p->LogFileNameOffset = static_cast<ULONG>(sizeof(EVENT_TRACE_PROPERTIES) + (name_.size() + 1) * sizeof(wchar_t));
        std::memcpy(buffer_.data() + p->LogFileNameOffset, file_.c_str(), (file_.size() + 1) * sizeof(wchar_t));
        return p;
    }
    void end() {
        if (session_) ControlTraceW(session_, nullptr, properties(), EVENT_TRACE_CONTROL_STOP);
        session_ = 0;
    }
    void take(const EVENT_RECORD& e) {
        if (e.EventHeader.ProcessId != GetCurrentProcessId() || !IsEqualGUID(e.EventHeader.ProviderId, kProvider)) return;
        std::string name = "(no name)";
        // TraceLogging's own description: its size, tag bytes up to the first without the high bit, then the name.
        for (USHORT i = 0; i < e.ExtendedDataCount; ++i) {
            const auto& item = e.ExtendedData[i];
            if (item.ExtType != EVENT_HEADER_EXT_TYPE_EVENT_SCHEMA_TL) continue;
            const char* data = reinterpret_cast<const char*>(static_cast<ULONG_PTR>(item.DataPtr));
            size_t at = 2;
            while (at < item.DataSize && (data[at] & 0x80)) ++at;
            if (++at < item.DataSize) name.assign(data + at, strnlen(data + at, item.DataSize - at));
        }
        ++events_[name];
    }
    std::wstring name_, file_;
    std::vector<unsigned char> buffer_;
    TRACEHANDLE session_ = 0;
    std::map<std::string, int> events_;
};
constexpr GUID RuntimeTrace::kProvider;
} // namespace

// Kokoro TTS tells nobody what it speaks with. What ONNX Runtime writes while its Env is made comes before the call that
// turns its telemetry off can be made: the process, the graphics drivers and its own CPU library, not the model.
TEST_CASE("ONNX Runtime writes no telemetry about the model and its runs") {
    RuntimeTrace trace;
    if (!trace.start()) {
        std::printf("  skipped: a trace session takes an administrator\n");
        return;
    }
    std::string error;
    {
        KokoroModel model;
        REQUIRE_MESSAGE(model.load(join_path(g_model_dir, kModelFileName), module_directory(nullptr), synth_tuning(2), error), error);
        const std::vector<int64_t> ids = tokenize("h\u0259l\u02c8O.");
        const std::vector<float> style(kStyleDim, 0.0f);
        std::vector<float> audio;
        REQUIRE_MESSAGE(model.run(with_pads(ids), style.data(), 1.0f, audio, error) == KokoroModel::Result::ok, error);
    }
    size_t about_the_model = 0;
    for (const auto& [name, count] : trace.stop()) {
        const bool from_env = name == "ProcessInfo" || name == "DriverInfo" || name.starts_with("RegisterEpLibrary");
        std::printf("  %s: %d%s\n", name.c_str(), count, from_env ? " (as the Env is made)" : "");
        about_the_model += !from_env;
    }
    CHECK(about_the_model == 0);
}

// ---- voices the user added ----

namespace {
void put(const std::filesystem::path& path, const std::string& bytes) { std::ofstream(path, std::ios::binary) << bytes; }
std::string get(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
std::string npz(const std::string& table, const std::string& shape, char method = 0) {   // as numpy.savez writes it
    std::string header = "{'descr': '<f4', 'fortran_order': False, 'shape': " + shape + ", }";
    header.resize(117, ' ');
    header += '\n';
    const std::string npy = std::string("\x93NUMPY\x01\x00", 8) + static_cast<char>(header.size()) + '\0' + header + table;
    std::string local("PK\x03\x04", 4);
    local.resize(30);
    local[8] = method;
    local[26] = 5;
    return local + "x.npy" + npy + "PK and the rest of the zip";
}
} // namespace

TEST_CASE("an added voice's style table: raw or NumPy, and nothing else") {
    const auto dir = std::filesystem::temp_directory_path() / L"kokoro_sapi_tests" / L"added_style";
    std::filesystem::create_directories(dir);
    const auto file = dir / L"v.bin";
    const std::string raw = get(join_path(join_path(g_model_dir, kVoicesFolderName), L"af_heart.bin"));
    std::vector<float> table;
    std::string error;
    const auto reads = [&](const std::string& bytes) { put(file, bytes); table.clear(); return VoiceStore::read_added(file.wstring(), table, error); };
    for (const std::string& good : {raw, npz(raw, "(510, 1, 256)"), npz(raw, "(510, 1, 256)").substr(35)}) {
        REQUIRE_MESSAGE(reads(good), error);
        REQUIRE(table.size() == kStyleTableRows * kStyleDim);
        CHECK(std::memcmp(table.data(), raw.data(), raw.size()) == 0);
    }
    std::string nan = raw;
    nan.replace(400, 4, std::string("\x00\x00\xc0\x7f", 4));
    for (const std::string& bad : {std::string(), std::string("PK\x03\x04"), raw.substr(1), raw + raw, npz(raw, "(256, 510)"), npz(raw, "(510, 1, 256)", 8),
                                   npz(raw.substr(500), "(510, 1, 256)").substr(0, 400000), nan}) {
        error.clear();
        CHECK_FALSE(reads(bad));
        CHECK_FALSE(error.empty());
        CHECK(table.empty());
    }
    std::filesystem::remove_all(dir);
}

namespace {
std::string huge_table() {
    const std::vector<float> table(static_cast<size_t>(kStyleTableRows) * kStyleDim, 3e38f);
    return {reinterpret_cast<const char*>(table.data()), table.size() * sizeof(float)};
}
std::string sha256_hex(const std::string& bytes) {
    unsigned char hash[32]{};
    BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())), static_cast<ULONG>(bytes.size()), hash, sizeof hash);
    std::string hex;
    for (const unsigned char b : hash) { hex += "0123456789abcdef"[b >> 4]; hex += "0123456789abcdef"[b & 15]; }
    return hex;
}
} // namespace

TEST_CASE("eSpeak NG's files of another version are sound when files.sha256 says so") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / L"kokoro_sapi_tests" / L"espeak_other";
    fs::remove_all(dir);
    fs::create_directories(dir.parent_path());
    fs::copy(g_espeak_data, dir, fs::copy_options::recursive);
    fs::remove(dir / L"files.sha256");
    std::string error;
    int warned = 0;
    on_espeak_file_damaged([&](const std::wstring&) { ++warned; });
    const auto list = [&] {
        std::string text;
        for (const auto& e : fs::recursive_directory_iterator(dir))
            if (e.is_regular_file() && e.path().filename() != L"files.sha256")
                text += sha256_hex(get(e.path())) + "  " + to_utf8(fs::relative(e.path(), dir).wstring()) + "\n";
        put(dir / L"files.sha256", text);
    };
    CHECK(espeak_core_files_ok(dir.wstring(), error));
    for (const wchar_t* name : {L"phondata", L"es_dict"}) put(dir / name, get(dir / name) + "x");
    CHECK_FALSE(espeak_core_files_ok(dir.wstring(), error));
    CHECK_FALSE(espeak_dictionary_ok(dir.wstring(), "es", error));
    CHECK(warned == 2);
    list();
    error.clear();
    CHECK(espeak_core_files_ok(dir.wstring(), error));
    CHECK(espeak_dictionary_ok(dir.wstring(), "es", error));
    CHECK(error.empty());
    CHECK(warned == 2);
    for (const wchar_t* name : {L"phondata", L"es_dict"}) put(dir / name, get(dir / name) + "y");   // damaged after all
    CHECK_FALSE(espeak_core_files_ok(dir.wstring(), error));
    CHECK_FALSE(espeak_dictionary_ok(dir.wstring(), "es", error));
    CHECK(warned == 4);
    on_espeak_file_damaged({});
    fs::remove_all(dir);
}

TEST_CASE("the backend: voices added beside the model folder") {
    namespace fs = std::filesystem;
    // Beside the test's model folder, so that the model can be a hard link
    const fs::path root = fs::path(parent_directory(g_model_dir)) / L"added_voice_test";
    fs::remove_all(root);
    fs::create_directories(root / L"model" / L"voices");
    const auto link = [](const fs::path& from, const fs::path& to) {
        std::error_code ec;
        fs::create_directories(to.parent_path());
        fs::create_hard_link(from, to, ec);
        if (ec) fs::copy_file(from, to);
    };
    const fs::path source = g_model_dir;
    link(source / kModelFileName, root / L"model" / kModelFileName);
    link(source / L"voices" / L"af_heart.bin", root / L"model" / L"voices" / L"af_heart.bin");
    fs::copy_file(source / kCatalogueFileName, root / L"model" / kCatalogueFileName);
    const auto add = [&](const std::wstring& id) {
        link(source / kModelFileName, root / L"voices" / id / (id + L".onnx"));
        fs::copy_file(source / L"voices" / L"am_michael.bin", root / L"voices" / id / (id + L".bin"));
    };
    add(L"am_first");
    const SynthTuning tuning = synth_tuning(choose_synth_threads(0, 0, performance_core_count(), logical_processor_count()).count);
    std::string error;
    CHECK_MESSAGE(check_added_voice((root / L"voices" / L"am_first").wstring(), tuning, error), error);
    {
        const auto b = make_kokoro_backend();
        REQUIRE_MESSAGE(b->load(BackendPaths{(root / L"model").wstring(), g_espeak_data, L"am_first"}, tuning, error), error);
        const auto samples = [&](const char* voice) {
            size_t n = 0;
            const uint32_t status = b->synthesize(voice, "The quick brown fox.", 1.0f, [] { return false; }, [&](std::vector<int16_t>&& pcm) { n += pcm.size(); }, error);
            return status == proto::kDoneOk ? n : 0;
        };
        const auto private_mb = [] {
            PROCESS_MEMORY_COUNTERS_EX m{};
            GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof m);
            return static_cast<double>(m.PrivateUsage) / 1048576.0;
        };
        const double one = private_mb();
        CHECK(samples("am_first") > 12000);
        CHECK(samples("af_heart") > 12000);   // Kokoro's own model, loaded only now
        const double two = private_mb();
        std::printf("  a second model: %.0f MB\n", two - one);
        CHECK(two - one > 200);
        CHECK(samples("bf_emma") > 12000);   // its file is missing here: the default voice speaks for it
        CHECK_FALSE(b->has_voice("am_second"));
        add(L"am_second");   // while the host runs
        CHECK(b->has_voice("am_second"));
        CHECK(samples("am_second") > 12000);
        CHECK(private_mb() - two < 150);   // in place of am_first's model
        put(root / L"voices" / L"am_second" / L"am_second.bin", "damaged");
        CHECK(samples("am_second") > 12000);   // the default voice speaks for it
        CHECK_FALSE(check_added_voice((root / L"voices" / L"am_second").wstring(), tuning, error));
        CHECK(error.find("am_second.bin") != std::string::npos);
        fs::remove_all(root / L"voices" / L"am_second");   // its model was read and let go: nothing holds the files
        // A program that is reading with it does not fall silent; an id that never was there is still unknown
        CHECK(b->has_voice("am_second"));
        CHECK(samples("am_second") > 12000);
        CHECK_FALSE(b->has_voice("am_never"));
        // Held by another program for a moment: the default voice, then its own again, though its files did not change
        add(L"am_held");
        add(L"am_held_too");
        HANDLE held[2]{};
        for (int i = 0; i < 2; ++i) {
            const std::wstring id = i == 0 ? L"am_held" : L"am_held_too";
            held[i] = CreateFileW((root / L"voices" / id / (id + L".bin")).c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            REQUIRE(held[i] != INVALID_HANDLE_VALUE);
        }
        const size_t as_default = samples("am_held");
        CHECK(as_default > 12000);
        CHECK(samples("am_held_too") == as_default);
        for (const HANDLE h : held) CloseHandle(h);
        // Not tried again at once, neither of them, though another voice failed since: a model takes a second to load,
        // before every sentence of two programs whose voices are both damaged
        CHECK(samples("am_held") == as_default);
        CHECK(samples("am_held_too") == as_default);
        Sleep(5500);
        CHECK(samples("am_held") == samples("am_first"));
        CHECK(samples("am_held") != as_default);
        CHECK(samples("am_held_too") != as_default);
        // A model that loads and does not run: the style input renamed to another row width cannot be made here, so a
        // table whose numbers overflow stands in for it: the audio is not a number
        add(L"am_nan");
        put(root / L"voices" / L"am_nan" / L"am_nan.bin", huge_table());
        CHECK_FALSE(check_added_voice((root / L"voices" / L"am_nan").wstring(), tuning, error));
        std::printf("  a table of huge numbers: %s\n", error.c_str());
        CHECK(samples("am_nan") > 12000);
        // A cancel reaches a model that loads after it
        b->cancel();
        CHECK(b->synthesize("am_first", "The quick brown fox.", 1.0f, [] { return false; }, [](std::vector<int16_t>&&) {}, error) == proto::kDoneCancelled);
        b->reset_cancel();
        CHECK(samples("am_first") > 12000);
    }
    fs::remove(root / L"voices" / L"am_first" / L"am_first.onnx");
    put(root / L"voices" / L"am_first" / L"am_first.onnx", "no model");
    CHECK_FALSE(check_added_voice((root / L"voices" / L"am_first").wstring(), tuning, error));
    {   // the user's voice is broken when the host starts: Kokoro's own model loads
        const auto b = make_kokoro_backend();
        CHECK_MESSAGE(b->load(BackendPaths{(root / L"model").wstring(), g_espeak_data, L"am_first"}, tuning, error), error);
    }
    fs::remove_all(root);
}

TEST_CASE("an added English voice gets eSpeak NG's phonemes, without language flags") {
    std::string error, with_flags, without;
    REQUIRE_MESSAGE(espeak_initialize(g_espeak_data, error), error);
    G2P g2p;
    g2p.load(join_path(g_model_dir, kLexiconFolderName), false);
    std::vector<std::string> added, own;
    const char* text = "The record was read at the caf\u00e9, d\u00e9j\u00e0 vu.";
    REQUIRE(g2p.phonemes(added_voice(L"am_tom", L"x"), text, added, error));
    REQUIRE(g2p.phonemes(added_voice(L"am_tom", L""), text, own, error));
    REQUIRE(espeak_english_g2p(text, false, without, error, true));
    REQUIRE(added.size() == 1);
    CHECK(added[0] == without);
    CHECK(own != added);
    REQUIRE(espeak_english_g2p("\u043f\u0440\u0438\u0432\u0435\u0442 there", false, without, error, true));
    CHECK(without.find('(') == std::string::npos);
}

int main(int argc, char** argv) {
    std::vector<char*> rest;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if ((a == "--model-dir" || a == "--espeak-data") && i + 1 < argc) {
            (a == "--model-dir" ? g_model_dir : g_espeak_data) = to_utf16(argv[++i]);
            continue;
        }
        rest.push_back(argv[i]);
    }
    doctest::Context context(static_cast<int>(rest.size()), rest.data());
    return context.run();
}
