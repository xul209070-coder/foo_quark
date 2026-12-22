#pragma once

#include "component.h"

namespace foo_quark::metadata {

struct Subsong {
    std::uint32_t index = 0;
    library::Metadata tags;
};

// Call on a worker thread after registering the source in the music library.
std::vector<Subsong> scan(const library::Source& source, abort_callback& abort,
    const std::function<bool(std::vector<library::ScannedTrack>&)>& save = {});
std::vector<Subsong> scan_registered(const library::Source& source, abort_callback& abort,
    std::string_view fallback_album = {}, bool refresh_cover = false);
void restore_info(const library::ScannedTrack& track, file_info& info);

// Read and prepare an external CUE on the worker before registering it.
// Returns empty for a regular music source.
std::optional<library::CueSheet> prepare_cue(const library::Source& source, abort_callback& abort);
std::optional<library::CueSheet> prepare_cue(const library::Source& source, abort_callback& abort,
    const std::vector<quark::File>& directory);

// Returns up to 8 MiB of encoded front-cover image data. Empty means the
// decoder supplied no front cover or the image exceeded the size limit.
std::vector<std::uint8_t> front_cover(const library::Source& source, abort_callback& abort);

} // namespace foo_quark::metadata
