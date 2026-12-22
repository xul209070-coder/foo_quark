#pragma once

#include "metadata.h"

namespace foo_quark {

struct MusicImport {
    std::vector<library::TrackRef> items;
    std::size_t skipped = 0;
    std::string first_issue;
};

MusicImport scan_import(std::string account, std::string directory,
    const std::vector<quark::File>& listing, const std::vector<quark::File>& selection,
    threaded_process_status& status, abort_callback& abort);

} // namespace foo_quark
