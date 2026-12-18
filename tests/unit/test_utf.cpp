#include <doctest.h>
#include "utf.h"

using namespace kokoro_sapi;

TEST_CASE("UTF-16 to UTF-8 and back") {
    const std::wstring w = L"h\u00e9llo \u65e5\u672c \U0001F600";
    const std::string u = to_utf8(w);
    CHECK(u == "h\xC3\xA9llo \xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x98\x80");
    CHECK(to_utf16(u) == w);
}

TEST_CASE("empty strings") {
    CHECK(to_utf8(L"").empty());
    CHECK(to_utf16("").empty());
}
