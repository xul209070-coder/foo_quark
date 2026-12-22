#pragma once

#include "component.h"

namespace foo_quark {

void dock_browser(HWND parent, int width, int viewport_width, HWND manager);
void undock_browser(HWND parent);
void theme_browser(HWND parent, COLORREF background, COLORREF text, COLORREF accent,
    COLORREF selected, std::string_view font, int points);
#ifdef FOO_QUARK_INTEGRATION_FIXTURE
void fixture_append_import(const GUID& guid, const std::vector<library::TrackRef>& refs);
#endif

} // namespace foo_quark
