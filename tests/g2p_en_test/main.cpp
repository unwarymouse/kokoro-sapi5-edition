#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest.h>

#include <cstdio>
#include <cstring>

#include "en_tokenizer.h"
#include "en_unicode.h"
#include "parity_data.h"

// g2p_en_test [doctest options]            run the tests
// g2p_en_test --phonemize us|gb "text"     debug: print our tokens/tags and phonemes (recorded-espeak fallback)
int main(int argc, char** argv) {
  if (argc == 4 && std::strcmp(argv[1], "--phonemize") == 0) {
    using namespace kokoro_sapi::g2p_en;
    const bool gb = std::strcmp(argv[2], "gb") == 0;
    g2ptest::fixtures();
    g2ptest::corpus();
    for (const auto& t : g2ptest::g2p().tokenize(argv[3], gb)) std::printf("[%s/%s]%s", t.text.c_str(), t.tag.c_str(), t.whitespace.c_str());
    std::printf("\n");
    for (const auto& t : g2ptest::g2p().tokenize(argv[3], gb))
      for (const auto& s : subtokenize(uni::from_utf8(t.text))) std::printf("{%s}", uni::to_utf8(s).c_str());
    std::printf("\n%s\n", g2ptest::g2p().phonemize(argv[3], gb, g2ptest::fake_fallback()).c_str());
    return 0;
  }
  doctest::Context ctx(argc, argv);
  return ctx.run();
}
