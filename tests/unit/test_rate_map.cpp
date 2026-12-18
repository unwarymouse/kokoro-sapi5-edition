#include <doctest.h>
#include <cmath>
#include "rate_map.h"

using namespace kokoro_sapi;

TEST_CASE("rate 0 and speed 0 are Kokoro's own pace") {
    CHECK(kokoro_speed(0, 0) == doctest::Approx(1.0f));
}

TEST_CASE("SAPI rate is 3^(rate/10): faster above 0, slower below") {
    CHECK(rate_factor(10) == doctest::Approx(3.0f));
    CHECK(rate_factor(-10) == doctest::Approx(1.0f / 3.0f));
    CHECK(kokoro_speed(0, 5) == doctest::Approx(std::pow(3.0f, 0.5f)));     // 1.73x
    CHECK(kokoro_speed(0, -5) == doctest::Approx(std::pow(3.0f, -0.5f)));   // 0.58x
    CHECK(kokoro_speed(0, 3) > 1.0f);
    CHECK(kokoro_speed(0, -3) < 1.0f);
}

TEST_CASE("Speed moves in even steps of 0.1x, +-20 is three times faster or slower") {
    CHECK(speed_factor(1) == doctest::Approx(1.1f));
    CHECK(speed_factor(4) == doctest::Approx(1.4f));
    CHECK(speed_factor(20) == doctest::Approx(3.0f));
    CHECK(speed_factor(-3) == doctest::Approx(1.0f / 1.3f));
    CHECK(speed_factor(-20) == doctest::Approx(1.0f / 3.0f));
    CHECK(kokoro_speed(4, 0) == doctest::Approx(1.4f));
    CHECK(kokoro_speed(-5, 0) == doctest::Approx(1.0f / 1.5f));
}

TEST_CASE("speed setting and SAPI rate multiply") {
    CHECK(kokoro_speed(3, 2) == doctest::Approx(1.3f * rate_factor(2)));
    CHECK(kokoro_speed(-5, 2) == doctest::Approx(rate_factor(2) / 1.5f));
    CHECK(kokoro_speed(10, -6) == doctest::Approx(2.0f * rate_factor(-6)));   // 2 x 0.517 = 1.03
}

TEST_CASE("inputs are clamped (speed +-20, rate +-10) and the result to 0.5..2.0") {
    CHECK(kokoro_speed(0, 99) == doctest::Approx(kokoro_speed(0, 10)));
    CHECK(kokoro_speed(35, -10) == doctest::Approx(1.0f));        // 3 x 1/3
    CHECK(kokoro_speed(0, 10) == doctest::Approx(2.0f));           // 3x asked, 2x the most
    CHECK(kokoro_speed(0, -10) == doctest::Approx(0.5f));          // a third asked, half the least
    CHECK(kokoro_speed(20, 10) == doctest::Approx(kMaxKokoroSpeed));
    CHECK(kokoro_speed(-20, -10) == doctest::Approx(kMinKokoroSpeed));
    CHECK(clamp_kokoro_speed(NAN) == doctest::Approx(1.0f));
    CHECK(clamp_kokoro_speed(1.5f) == doctest::Approx(1.5f));
    CHECK(clamp_kokoro_speed(0.1f) == doctest::Approx(0.5f));
}
