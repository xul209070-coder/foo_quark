#pragma once

#include "library/library.h"

namespace foo_quark::metadata {

bool damaged_catalog_value(std::string_view value);
bool catalog_field(std::string_view field);
bool repair_catalog_tags(library::ScannedTrack& song, std::string_view filename, std::string_view album_folder);

} // namespace foo_quark::metadata
