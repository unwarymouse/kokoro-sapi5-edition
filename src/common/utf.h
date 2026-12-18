#pragma once
#include <string>
#include <string_view>

namespace kokoro_sapi {
std::string to_utf8(std::wstring_view text);
std::wstring to_utf16(std::string_view utf8);
}
