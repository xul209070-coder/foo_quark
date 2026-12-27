#include "cue_repair.h"
#include "audio_cache.h"
#include "cue_text.h"
#include "foobox_workspace.h"
#include "metadata.h"

#include <map>
#include <unordered_set>

namespace foo_quark {

void repair_whole_cues(library::Id playlist, const std::vector<std::string>& files) {
    if (files.empty() || files.size() > 128) throw std::invalid_argument("请分批选择要修复的整轨。");
    const std::unordered_set<std::string> wanted(files.begin(), files.end());
    std::vector<library::Source> sources;
    for (const auto& entry : music_library().playlist_entries(playlist)) {
        if (entry.subsong == 0 && wanted.contains(entry.track.source.path.fid))
            sources.push_back(entry.track.source);
    }
    if (sources.size() != wanted.size()) throw std::invalid_argument("所选整轨曲目已变化，请重新选择。");
    using Replacements = std::map<std::string, std::vector<library::TrackRef>>;
    auto replacements = std::make_shared<Replacements>();
    auto failures = std::make_shared<unsigned>(0);
    auto job = threaded_process_callback_lambda::create({},
        [sources = std::move(sources), replacements, failures](threaded_process_status& status, abort_callback& abort) {
            BulkMetadataReadScope metadata_only;
            std::map<std::string, std::vector<quark::File>> listings;
            auto& client = drive_client();
            const auto cancel = [&] { return abort.is_aborting(); };
            size_t position = 0;
            for (const auto& source : sources) {
                abort.check();
                status.set_progress(++position, sources.size());
                status.set_item(source.path.name.c_str());
                try {
                    auto hit = listings.find(source.parent);
                    if (hit == listings.end()) hit = listings.emplace(source.parent, client.list(source.parent, cancel)).first;
                    const auto& files = hit->second;
                    const auto expected = source.path.name.substr(0, source.path.name.rfind('.')) + ".cue";
                    std::vector<const quark::File*> matches;
                    for (const auto& file : files) {
                        if (!file.folder && _stricmp(file.name.c_str(), expected.c_str()) == 0)
                            matches.push_back(&file);
                    }
                    if (matches.size() != 1) { ++*failures; continue; }
                    const auto& candidate = *matches.front();
                    if (candidate.size > INT64_MAX || candidate.modified > INT64_MAX) { ++*failures; continue; }
                    const library::Source sheet{{source.path.account, candidate.id, candidate.name}, source.parent,
                        static_cast<library::Id>(candidate.size), static_cast<library::Id>(candidate.modified)};
                    const auto prepared = metadata::prepare_cue(sheet, abort, files, true);
                    if (!prepared || prepared->targets.size() != 1 ||
                        prepared->targets.front().source.path.fid != source.path.fid) {
                        ++*failures;
                        continue;
                    }
                    auto& store = music_library();
                    store.store_cue(*prepared);
                    metadata::scan_registered(sheet, abort);
                    const auto checked = store.scan_snapshot(sheet);
                    if (!checked || checked->tracks.empty() || std::any_of(checked->tracks.begin(), checked->tracks.end(),
                        [](const auto& item) { return !item.subsong || item.duration <= 0; })) {
                        ++*failures;
                        continue;
                    }
                    auto& songs = (*replacements)[source.path.fid];
                    for (const auto& item : checked->tracks) songs.push_back({sheet.path.account, sheet.path.fid, item.subsong});
                } catch (const exception_aborted&) { throw; }
                catch (const exception_io_net_credentials&) { ++*failures; break; }
                catch (const std::exception&) { ++*failures; }
            }
        }, [playlist, replacements, failures](auto, bool aborted) {
            if (aborted || replacements->empty()) return;
            try {
                foobox::flush_edits();
                auto& store = music_library();
                const auto baseline = store.playlist_projection();
                auto edited = baseline;
                const auto target = std::find_if(edited.begin(), edited.end(),
                    [&](const auto& item) { return item.id == playlist; });
                if (target == edited.end()) return;
                std::vector<library::TrackRef> updated;
                for (const auto& ref : target->tracks) {
                    const auto replacement = replacements->find(ref.fid);
                    if (ref.subsong || replacement == replacements->end()) updated.push_back(ref);
                    else {
                        for (const auto& song : replacement->second)
                            if (std::find(target->tracks.begin(), target->tracks.end(), song) == target->tracks.end())
                                updated.push_back(song);
                    }
                }
                target->tracks = std::move(updated);
                if (!store.sync_playlist_projection(baseline, edited))
                    throw std::runtime_error("歌单已变化，请重试分轨修复。");
                foobox::refresh();
                console::formatter message;
                message << "foo_quark CUE 已修复整轨 " << replacements->size() << " 项，未匹配或读取失败 " << *failures << " 项。";
            } catch (const std::exception& error) { popup_message::g_show(error.what(), "夸克 CUE 修复"); }
        });
    threaded_process::g_run_modeless(job, threaded_process::flag_show_abort |
        threaded_process::flag_show_progress | threaded_process::flag_show_item |
        threaded_process::flag_show_delayed, core_api::get_main_window(), "修复选中夸克整轨");
}

} // namespace foo_quark
