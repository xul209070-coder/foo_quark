#pragma once

#include "component.h"

namespace foo_quark::artwork {

std::string album_directory(std::string_view account, std::string_view directory);

void observe_folders(std::string_view parent, const std::vector<quark::File>& files);
std::vector<std::uint8_t> front(const library::TrackPath& path, const char* album, abort_callback& abort);
void scan_playlist(t_size playlist, bool refresh, metadb_handle_list_cref selected);

} // namespace foo_quark::artwork
