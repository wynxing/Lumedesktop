#pragma once
#include <string>
#include <string_view>

namespace lume::ui {

// Simplified Chinese to Taiwan Traditional Chinese.
// wchar_t text is UTF-16 on Windows and UTF-32 elsewhere.
// Matching prefers the longest phrase, then a single character.
// The tables are a compact OpenCC cn->tw subset kept in static data.
std::wstring ToTraditional(std::wstring_view text);

}  // namespace lume::ui
