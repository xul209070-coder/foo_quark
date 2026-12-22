#pragma once

#include <windows.h>

#include <cstdint>
#include <vector>

namespace foo_quark {

// Call from the owner window's UI thread.
void show_cover_preview(HWND parent, const std::vector<std::uint8_t>& bytes);

}  // namespace foo_quark
