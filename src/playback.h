#pragma once

#include "component.h"

namespace foo_quark {

void play_entries(const std::vector<library::PlaylistEntry>& entries, std::size_t first);
void remove_playback_playlist();

}  // namespace foo_quark
