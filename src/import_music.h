#pragma once

#include "metadata.h"
#include <unordered_set>

namespace foo_quark {

struct MusicImport {
    struct Issue { library::Source source; std::string reason, detail; };
    std::vector<library::TrackRef> items;
    std::vector<Issue> issues;
    std::size_t files = 0, audio = 0, cues = 0, cue_tracks = 0, duplicates = 0, unsupported = 0;
    std::size_t skipped = 0;
    std::string first_issue;
};

MusicImport scan_import(std::string account, std::string directory,
    const std::vector<quark::File>& listing, const std::vector<quark::File>& selection,
    threaded_process_status& status, abort_callback& abort,
    const std::unordered_set<std::string>& existing_audio = {});

} // namespace foo_quark
