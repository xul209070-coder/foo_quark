#include "import_music.h"
#include "cue_text.h"
#include "audio_cache.h"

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

const quark::File* cover_candidate(const std::vector<quark::File>& files) {
    for (const auto* name : {"cover.jpg", "cover.jpeg", "cover.png", "folder.jpg", "folder.png", "front.jpg", "front.png"}) {
        const auto match = std::find_if(files.begin(), files.end(), [&](const quark::File& file) {
            return !file.folder && file.size >= 8 && file.size <= 8 * 1024 * 1024 &&
                pfc::stricmp_ascii(file.name.c_str(), name) == 0;
        });
        if (match != files.end()) return &*match;
    }
    return nullptr;
}

} // namespace

MusicImport scan_import(std::string account, std::string directory,
    const std::vector<quark::File>& listing, const std::vector<quark::File>& selection,
    threaded_process_status& status, abort_callback& abort) {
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
    std::unordered_map<std::string, quark::File> images;
    if (const auto* image = cover_candidate(listing)) images.emplace(directory, *image);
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
        if (!library::is_music_filename(file.name) || !file.size || file.size > INT64_MAX ||
            file.modified > INT64_MAX || !seen.insert(file.id).second) return;
        pending.push_back({{{account, file.id, file.name}, parent, static_cast<std::int64_t>(file.size),
            static_cast<std::int64_t>(file.modified)}, folder, explicit_file, {}});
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
        if (const auto* image = cover_candidate(files)) images.emplace(id, *image);
        // Retain full listings only for directories whose CUE parser needs siblings.
        if (std::any_of(files.begin(), files.end(), [](const auto& f) {
                return !f.folder && cue::is_cue_filename(f.name);
            })) directories.emplace(id, std::move(files));
    }
    if (pending.size() > 32768) throw std::runtime_error("本次导入超过 32,768 个文件，请分批导入。");
    if (pending.empty()) return result;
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
            if (prepare_cue) {
                sheet = metadata::prepare_cue(source, abort, directories.at(source.parent));
                if (!sheet) return;
                store.store_cue(*sheet);
            } else {
                store.upsert_sources({source});
            }
            auto snapshot = store.scan_snapshot(source);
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
            if (sheet) for (const auto& target : sheet->targets) covered.insert(target.source.path.fid);
        } catch (const exception_aborted&) {
            throw;
        } catch (const exception_io_net_credentials&) {
            throw;
        } catch (const quark::Error& e) {
            if (authentication_error(e)) throw;
            skip(e.what());
        } catch (const std::exception& e) {
            skip(prepare_cue ? "CUE 分轨读取失败。" :
                library::is_iso_filename(source.path.name) ? "当前解码组件无法解析此网盘 ISO。" : e.what());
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
        advance();
    }
    std::unordered_map<std::string, std::vector<const library::Source*>> need_cover;
    for (const auto& item : pending) {
        if (item.songs.empty() || !images.contains(item.source.parent)) continue;
        const auto dependencies = store.cue_dependencies(item.source);
        if (std::any_of(dependencies.begin(), dependencies.end(), [&](const auto& source) { return store.cover(source).has_value(); }))
            continue;
        if (!store.cover(item.source)) need_cover[item.source.parent].push_back(&item.source);
    }
    for (const auto& [parent, sources] : need_cover) {
        abort.check();
        const auto& image = images.at(parent);
        status.set_item(image.name.c_str());
        try {
            auto reader = client.open({image.id, image.size, image.modified});
            library::CoverAsset cover{{}, std::vector<std::uint8_t>(static_cast<std::size_t>(image.size))};
            for (std::size_t offset = 0; offset < cover.bytes.size();) {
                while (audio_cache().foreground_busy()) abort.sleep(0.025);
                const auto count = (std::min)(AudioCache::block_bytes, cover.bytes.size() - offset);
                if (reader->read_at(offset, cover.bytes.data() + offset, count, cancel) != count)
                    throw exception_io_data("封面读取不完整。");
                offset += count;
            }
            cover.mime = cover.bytes.front() == 0x89 ? "image/png" : "image/jpeg";
            for (const auto* source : sources) store.save_cover(*source, cover);
        } catch (const quark::Error& e) {
            if (authentication_error(e)) throw;
        } catch (const exception_io_data&) {
            // Optional directory artwork can be absent, unsupported or truncated.
        }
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
