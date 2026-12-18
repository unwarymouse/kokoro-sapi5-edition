// The Kokoro backend's parts against the reference fixtures (tests/fixtures/g2p, made with kokoro 0.9.4, misaki 0.9.4,
// phonemizer-fork 3.3.2 and eSpeak NG 1.52.0), then the backend itself on the real model. Usage:
//   kokoro_test [--model-dir <dir>] [--espeak-data <dir>] [doctest options]
// The defaults are the build's own: build/model (python build.py build lays it out) and
// third_party/espeak-ng/espeak-ng-data (python build.py espeak).
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest.h>
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <json.hpp>
#include "audio_trim.h"
#include "espeak_g2p.h"
#include "paths.h"
#include "phonemizer.h"
#include "protocol.h"
#include "synth_backend.h"
#include "synth_tuning.h"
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

TEST_CASE("for information: English sentences through eSpeak alone (the stand-in until the lexicon G2P)") {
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
    std::string phonemes, error;
    REQUIRE(espeak_english_g2p(text, false, phonemes, error));
    const auto ids = tokenize(phonemes);
    const auto pieces = split_tokens(ids);
    std::printf("  %zu characters, %zu tokens, %zu runs\n", text.size(), ids.size(), pieces.size());
    CHECK(ids.size() > kMaxPhonemeTokens);
    CHECK(pieces.size() >= 2);
    const Rendered r = render("af_heart", text);
    REQUIRE_MESSAGE(r.status == proto::kDoneOk, r.error);
    const double seconds = static_cast<double>(r.pcm.size()) / proto::kOutputSampleRate;
    std::printf("  %.1f s of audio in %.0f ms\n", seconds, r.ms);
    CHECK(seconds / static_cast<double>(code_points(text)) >= 0.03);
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
