#pragma once

#include "library/library.h"

namespace foo_quark::cue {

inline constexpr std::size_t max_bytes = 256 * 1024;

bool is_cue_filename(std::string_view filename);
bool is_media_alias(std::string_view filename);
std::string_view album_performer(std::string_view sanitized);

struct Binding {
    std::string alias;
    library::Source source;
};

struct Sheet {
    std::string text;
    std::vector<Binding> files;
};

Sheet sanitize(std::string_view bytes, const library::Source& cue_source,
               const std::vector<library::Source>& siblings, bool relink_same_basename = false);

} // namespace foo_quark::cue
