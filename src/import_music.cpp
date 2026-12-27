#include "import_music.h"
#include "cue_text.h"
#include "audio_cache.h"
#include "external_cover.h"

#include <algorithm>
#include <charconv>
#include <deque>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace foo_quark {
namespace {

struct ImportedSong {
    std::uint32_t subsong = 0;
    unsigned disc = UINT_MAX;
    unsigned track = UINT_MAX;
};

struct Pending {
    library::Source source;
    std::string folder;
    bool explicit_file = false;
    std::vector<ImportedSong> songs;
    std::string album, artist;
};

std::string value(const library::ScannedTrack& song, std::string_view name) {
    for (const auto& field : song.tags) {
        if (pfc::stricmp_ascii(field.name.c_str(), name.data()) == 0) return field.values.front();
    }
    return {};
}

unsigned ordinal(const library::ScannedTrack& song, std::string_view field) {
    const auto text = value(song, field);
    unsigned number = UINT_MAX;
    std::from_chars(text.data(), text.data() + text.size(), number);
    return number;
}

} // namespace

MusicImport scan_import(std::string account, std::string directory,
    const std::vector<quark::File>& listing, const std::vector<quark::File>& selection,
    threaded_process_status& status, abort_callback& abort, const std::unordered_set<std::string>& existing_audio) {
    auto& client = drive_client();
    auto& store = music_library();
    const auto cancel = [&] { return abort.is_aborting(); };
    MusicImport result;
    if (selection.empty()) return result;
    const auto& selected = selection.front();
    const auto credential = client.open({selected.id, (std::max)(std::uint64_t{1}, selected.size), selected.modified});
    credential->check_active(cancel);
    const auto skip = [&](std::string reason) {
        ++result.skipped;
        if (result.first_issue.empty()) result.first_issue = std::move(reason);
    };
    using Listing = std::vector<quark::File>;
    std::map<std::string, Listing> directories;
    directories.emplace(directory, listing);
    artwork::observe_folders(directory, listing);
    std::deque<std::pair<std::string, std::string>> todo;
    std::unordered_set<std::string> visited{directory};
    std::unordered_set<std::string> seen;
    std::vector<Pending> pending;
    const auto enqueue = [&](const quark::File& file, const std::string& parent, const std::string& folder,
                             bool explicit_file) {
        if (file.folder) {
            if (visited.insert(file.id).second) todo.emplace_back(file.id, file.name);
            return;
        }
        ++result.files;
        library::Source source{{account, file.id, file.name}, parent,
            file.size <= INT64_MAX ? static_cast<std::int64_t>(file.size) : -1,
            file.modified <= INT64_MAX ? static_cast<std::int64_t>(file.modified) : -1};
        if (!seen.insert(file.id).second) { ++result.duplicates; return; }
        if (!library::is_music_filename(file.name) || source.size <= 0 || source.modified < 0) {
            ++result.unsupported;
            result.issues.push_back({std::move(source), "unsupported_or_invalid", {}});
            return;
        }
        if (cue::is_cue_filename(file.name)) ++result.cues;
        else {
            ++result.audio;
            if (existing_audio.contains(file.id)) { ++result.duplicates; return; }
        }
        pending.push_back({std::move(source), folder, explicit_file, {}});
    };
    for (const auto& file : selection) enqueue(file, directory, {}, true);
    while (!todo.empty()) {
        abort.check();
        if (visited.size() > 4096 || pending.size() > 32768)
            throw std::runtime_error("本次导入超过 4,096 个目录或 32,768 个文件，请分批导入。");
        auto [id, name] = std::move(todo.front());
        todo.pop_front();
        status.set_item(name.c_str());
        auto files = client.list(id, cancel);
        for (const auto& file : files) enqueue(file, id, name, false);
        artwork::observe_folders(id, files);
        // Retain full listings only for directories whose CUE parser needs siblings.
        if (std::any_of(files.begin(), files.end(), [](const auto& f) {
                return !f.folder && cue::is_cue_filename(f.name);
            })) directories.emplace(id, std::move(files));
    }
    if (pending.size() > 32768) throw std::runtime_error("本次导入超过 32,768 个文件，请分批导入。");
    if (pending.empty()) return result;
    std::optional<BulkMetadataReadScope> bulk;
    if (pending.size() >= 256) bulk.emplace();
    credential->check_active(cancel);
    const auto authentication_error = [](const quark::Error& e) {
        return e.kind() == quark::ErrorKind::login || e.kind() == quark::ErrorKind::credential ||
            e.kind() == quark::ErrorKind::cancelled;
    };
    std::unordered_set<std::string> covered;
    const auto scan = [&](Pending& item, bool prepare_cue) {
        abort.check();
        credential->check_active(cancel);
        status.set_item(item.source.path.name.c_str());
        auto& source = item.source;
        try {
            std::optional<library::CueSheet> sheet;
            auto snapshot = store.scan_snapshot(source);
            if (prepare_cue && !snapshot) {
                sheet = metadata::prepare_cue(source, abort, directories.at(source.parent));
                if (!sheet) return;
                store.store_cue(*sheet);
            } else if (!prepare_cue) {
                store.upsert_sources({source});
            }
            if (!snapshot) {
                metadata::scan_registered(source, abort, item.folder);
                snapshot = store.scan_snapshot(source);
            }
            if (!snapshot) throw exception_io_data("没有可用的音乐信息。");
            const auto& first = snapshot->tracks.front();
            item.album = value(first, "album");
            if (item.album.empty()) item.album = item.folder;
            item.artist = value(first, "album artist");
            if (item.artist.empty()) item.artist = value(first, "albumartist");
            if (item.artist.empty()) item.artist = value(first, "artist");
            for (const auto& song : snapshot->tracks) {
                item.songs.push_back({song.subsong, ordinal(song, "discnumber"), ordinal(song, "tracknumber")});
            }
            if (!item.explicit_file) {
                std::stable_sort(item.songs.begin(), item.songs.end(), [](const auto& a, const auto& b) {
                    return std::pair{a.disc, a.track} < std::pair{b.disc, b.track};
                });
            }
            if (prepare_cue) {
                result.cue_tracks += item.songs.size();
                for (const auto& target : snapshot->dependencies) covered.insert(target.path.fid);
            }
        } catch (const exception_aborted&) {
            throw;
        } catch (const exception_io_net_credentials&) {
            throw;
        } catch (const quark::Error& e) {
            if (authentication_error(e)) throw;
            skip(e.what());
            result.issues.push_back({source, "read_error", e.what()});
        } catch (const std::exception& e) {
            skip(prepare_cue ? "CUE 分轨读取失败。" :
                library::is_iso_filename(source.path.name) ? "当前解码组件无法解析此网盘 ISO。" : e.what());
            result.issues.push_back({source, prepare_cue ? "cue_failed" :
                library::is_iso_filename(source.path.name) ? "iso_failed" : "metadata_failed_kept", e.what()});
        }
        if (item.songs.empty() && !prepare_cue && !library::is_iso_filename(source.path.name)) {
            // A temporary tag failure must not make a normal, playable source unimportable.
            store.scan_failed(source, "unreadable");
            item.songs.push_back({0});
            item.album = item.folder;
        }
    };
    std::size_t progress = 0;
    const auto advance = [&] { status.set_progress(++progress, pending.size()); };
    for (auto& item : pending) {
        if (!cue::is_cue_filename(item.source.path.name)) continue;
        scan(item, true);
        advance();
    }
    for (auto& item : pending) {
        if (cue::is_cue_filename(item.source.path.name)) continue;
        if (item.explicit_file || !covered.contains(item.source.path.fid)) scan(item, false);
        else result.issues.push_back({item.source, "cue_backing_audio", {}});
        advance();
    }
    credential->check_active(cancel);
    abort.check();

    struct Group {
        std::vector<const Pending*> files;
    };
    std::vector<Group> groups;
    std::map<std::pair<std::string, std::string>, std::size_t> album_groups;
    for (const auto& file : pending) {
        if (file.songs.empty()) continue;
        if (file.explicit_file) {
            groups.push_back({{&file}});
            continue;
        }
        const auto [hit, inserted] = album_groups.try_emplace({file.artist, file.album}, groups.size());
        if (inserted) groups.emplace_back();
        groups[hit->second].files.push_back(&file);
    }
    for (auto& group : groups) {
        std::stable_sort(group.files.begin(), group.files.end(), [](const Pending* a, const Pending* b) {
            const auto key = [](const Pending* item) {
                return std::pair{item->songs.front().disc, item->songs.front().track};
            };
            return key(a) < key(b);
        });
        for (const auto* file : group.files) {
            for (const auto& song : file->songs)
                result.items.push_back({account, file->source.path.fid, song.subsong});
        }
    }
    return result;
}

} // namespace foo_quark
