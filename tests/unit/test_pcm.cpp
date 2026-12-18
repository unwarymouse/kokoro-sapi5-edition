#include <doctest.h>
#include <cmath>
#include "pcm.h"

using namespace kokoro_sapi;

TEST_CASE("float to 16-bit PCM keeps the length, rounds and clips") {
    const float in[] = {0.0f, 0.5f, -0.5f, 1.0f, -1.0f, 2.0f, -2.0f, NAN};
    const auto p = to_pcm16(in, std::size(in));
    REQUIRE(p.size() == std::size(in));
    CHECK(p[0] == 0);
    CHECK(p[1] == 16384);   // 0.5 * 32767 = 16383.5, rounded to even
    CHECK(p[2] == -16384);
    CHECK(p[3] == 32767);
    CHECK(p[4] == -32767);
    CHECK(p[5] == 32767);
    CHECK(p[6] == -32768);
    CHECK(p[7] == 0);       // NaN is silence
    CHECK(to_pcm16(nullptr, 5).empty());
    CHECK(to_pcm16(in, 0).empty());
}

TEST_CASE("conversion clips and gain scales") {
    const float loud[] = {2.0f, -2.0f, 0.5f};
    auto p = to_pcm16(loud, 3);
    CHECK(p[0] == 32767); CHECK(p[1] == -32768); CHECK(p[2] == doctest::Approx(16383).epsilon(0.01));
    apply_gain(p, 0.5f);
    CHECK(p[0] == doctest::Approx(16383).epsilon(0.01));
    apply_gain(p, 4.0f);
    CHECK(p[0] == 32767);
}

TEST_CASE("apply_gain_limited: transparent below the knee, loud peaks bend under full scale") {
    std::vector<int16_t> unity = {1000, -1000};
    apply_gain_limited(unity, 1.0f);
    CHECK(unity[0] == 1000); CHECK(unity[1] == -1000);
    std::vector<int16_t> mild = {16000};
    apply_gain_limited(mild, 1.25f);   // 0.61 of full scale: below the knee, plain gain
    CHECK(mild[0] == 20000);
    std::vector<int16_t> a = {20000};
    apply_gain_limited(a, 2.0f);
    CHECK(a[0] > 26214); CHECK(a[0] <= 32767);
    std::vector<int16_t> loud = {30000, -30000};
    apply_gain_limited(loud, 4.0f);
    CHECK(loud[0] > 32000); CHECK(loud[0] <= 32767); CHECK(loud[1] < -32000);
    std::vector<int16_t> b = {25000};
    apply_gain_limited(b, 2.0f);
    CHECK(a[0] < b[0]);   // monotonic
    std::vector<int16_t> zero = {12345, -32768};
    apply_gain_limited(zero, 0.0f);
    CHECK(zero[0] == 0); CHECK(zero[1] == 0);
}
