#pragma once
#include <windows.h>
#include <string>

namespace kokoro_sapi::settings {

struct DialogContext;

// --screenshot <dir>: <dir>\voice-<theme_name>.png and <dir>\speech-text-<theme_name>.png, each tab of the window
// opened hidden on `ctx` (no voice check), painted in the theme already chosen (theme::init). 0 = both saved.
int save_screenshots(HINSTANCE instance, const DialogContext& ctx, const std::wstring& dir, const std::wstring& theme_name);

} // namespace kokoro_sapi::settings
