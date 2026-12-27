#include "metadata.h"
#include "cue_text.h"
#include "audio_cache.h"
#include "vfs_diagnostics.h"
#include "external_cover.h"
#include "catalog_repair.h"

#include <array>
#include <fstream>
#include <mutex>
#include <unordered_set>

namespace foo_quark::metadata {

namespace {

std::timed_mutex scan_mutex;

// Some ordinary inputs only return tags physically present in the file on
// playback or reload. Restore missing local catalog tags through metadb.
class CatalogTagRepair : public metadb_io_callback {
public:
    void on_changed_sorted(metadb_handle_list_cref items, bool from_hook) override {
        if (from_hook) return;
        metadb_handle_list affected;
        for (const auto& item : items) {
            const auto path = library::parse_track_uri(item->get_path());
            if (!path || library::is_cue_alias(path->name)) continue;
            file_info_impl info;
            item->get_info(info);
            const auto title = info.meta_get("title", 0), album = info.meta_get("album", 0),
                artist = info.meta_get("artist", 0);
            if ((title && *title && _stricmp(title, "audio") != 0 && !damaged_catalog_value(title)) &&
                album && *album && !damaged_catalog_value(album) && artist && *artist && !damaged_catalog_value(artist) &&
                !(path->name == "audio.qcue" && info.info_get("referenced_file"))) continue;
            affected.add_item(item);
        }
        if (affected.size() == 0) return;
        fb2k::inMainThread([items = std::move(affected)] {
            try {
                const auto hints = metadb_hint_list_v3::create();
                bool dirty = false;
                for (const auto& item : items) {
                    const auto path = library::parse_track_uri(item->get_path());
                    if (!path) continue;
                    const auto track = music_library().find_track(path->account, path->fid);
                    if (!track) continue;
                    file_info_impl info;
                    const auto has_info = item->get_info(info);
                    auto snapshot = music_library().scan_snapshot(track->source);
                    if (!snapshot) continue;
                    const bool cue = path->name == "audio.qcue";
                    if (cue) complete_cue_catalog(*snapshot);
                    const auto index = item->get_subsong_index();
                    for (const auto& song : snapshot->tracks) {
                        if (song.subsong != index) continue;
                        if (!has_info) restore_info(song, info);
                        const bool changed = merge_saved_tags(song, info, cue);
                        if (changed || !has_info) {
                            const auto stats = filesystem::g_get_stats2(item->get_path(), stats2_legacy,
                                fb2k::noAbort).to_legacy();
                            hints->add_hint_forced(item, info, stats, true);
                            dirty = true;
                        }
                        break;
                    }
                }
                if (dirty) hints->on_done();
            } catch (const std::exception&) {}
        });
    }
};

static service_factory_single_t<CatalogTagRepair> catalog_tag_repair;

} // namespace

void complete_cue_catalog(library::ScanSnapshot& snapshot) {
    if (!cue::is_cue_filename(snapshot.source.path.name)) return;
    const auto& path = snapshot.source.path;
    const auto text = music_library().cue_text(path.account, path.fid);
    if (!text) return;
    const auto performer = cue::album_performer(*text);
    if (performer.empty()) return;
    for (auto& song : snapshot.tracks) {
        const auto has_artist = std::any_of(song.tags.begin(), song.tags.end(), [](const auto& field) {
            return (_stricmp(field.name.c_str(), "album artist") == 0 ||
                _stricmp(field.name.c_str(), "albumartist") == 0) &&
                !field.values.empty() && !field.values.front().empty();
        });
        if (!has_artist) song.tags.push_back({"ALBUM ARTIST", {std::string(performer)}});
    }
}

std::vector<Subsong> scan_registered(const library::Source& source, abort_callback& abort,
    std::string_view fallback_album, bool refresh_cover) {
    std::unique_lock lock(scan_mutex, std::defer_lock);
    while (!lock.try_lock_for(std::chrono::milliseconds(50))) abort.check();
    abort.check();
    MetadataReadScope background;
    auto& store = music_library();
    library::ScanSnapshot snapshot{source, {}, {}};
    const bool cue_file = cue::is_cue_filename(source.path.name);
    if (cue_file) snapshot.dependencies = store.cue_dependencies(source);
    auto result = scan(source, abort, [&](auto& tracks) {
        abort.check();
        std::string source_album;
        if (!cue_file) source_album = artwork::album_directory(source.path.account, source.parent);
        if (source_album.empty()) source_album = fallback_album;
        for (auto& track : tracks) {
            if (!cue_file) repair_catalog_tags(track, source.path.name, source_album);
            const auto fallback = [&](const char* name, std::string_view value) {
                if (value.empty()) return;
                for (auto& field : track.tags) {
                    if (pfc::stricmp_ascii(field.name.c_str(), name) != 0) continue;
                    if (field.values.empty() || field.values.front().empty()) field.values = {std::string(value)};
                    return;
                }
                track.tags.push_back({name, {std::string(value)}});
            };
            if (!cue_file) fallback("title", source.path.name);
            fallback("album", fallback_album);
        }
        snapshot.tracks = std::move(tracks);
        if (cue_file) complete_cue_catalog(snapshot);
        tracks = snapshot.tracks;
        return store.save_scan(snapshot);
    });
    if (BulkMetadataReadScope::active()) return result;
    if (vfs_diagnostics_enabled()) {
        for (const auto& track : snapshot.tracks) {
            file_info_impl info;
            restore_info(track, info);
            console::formatter message;
            message << "foo_quark info subsong=" << track.subsong << " seconds=" << track.duration
                << " rate=" << info.info_get_int("samplerate") << " channels=" << info.info_get_int("channels")
                << " bits=" << info.info_get_int("bitspersample") << " bitrate=" << info.info_get_int("bitrate");
        }
    }

    const auto& art_source = snapshot.dependencies.empty() ? source : snapshot.dependencies.front();
    try {
        auto bytes = !refresh_cover && store.cover(art_source) ? std::vector<std::uint8_t>{} : front_cover(art_source, abort);
        if (bytes.size() >= 8) {
            const auto mime = bytes.front() == 0x89 ? "image/png" : "image/jpeg";
            store.save_cover(art_source, {mime, std::move(bytes)});
        }
    } catch (const exception_aborted&) {
        throw;
    } catch (const std::exception&) {
        // An image error must not discard successfully scanned audio tags.
    }
    return result;
}

void repair_playlist_catalog(library::Id playlist) {
    auto counts = std::make_shared<std::array<std::size_t, 4>>();
    auto entries = music_library().playlist_entries(playlist);
    auto job = threaded_process_callback_lambda::create({},
        [entries = std::move(entries), counts](threaded_process_status& progress, abort_callback& abort) {
            std::unique_lock lock(scan_mutex, std::defer_lock);
            while (!lock.try_lock_for(std::chrono::milliseconds(50))) abort.check();
            std::unordered_set<std::string> seen;
            auto& store = music_library();
            std::size_t checked = 0;
            auto hints = std::make_shared<std::vector<std::tuple<metadb_handle_ptr, file_info_impl, t_filestats>>>();
            const auto publish = [&] {
                if (hints->empty()) return;
                fb2k::inMainThread([batch = std::exchange(hints,
                    std::make_shared<std::vector<std::tuple<metadb_handle_ptr, file_info_impl, t_filestats>>>())] {
                    const auto list = metadb_hint_list_v3::create();
                    for (const auto& [handle, info, stats] : *batch) list->add_hint_forced(handle, info, stats, true);
                    list->on_done();
                });
            };
            for (const auto& entry : entries) {
                abort.check();
                progress.set_progress(++checked, entries.size());
                const auto& source = entry.track.source;
                if (!seen.insert(source.path.account + '/' + source.path.fid).second) continue;
                auto saved = store.scan_snapshot(source);
                if (!saved) { ++(*counts)[2]; continue; }
                if (cue::is_cue_filename(source.path.name)) continue;
                const auto album = artwork::album_directory(source.path.account, source.parent);
                bool changed = false;
                for (auto& song : saved->tracks)
                    changed = repair_catalog_tags(song, source.path.name, album) || changed;
                const bool unresolved = std::any_of(saved->tracks.begin(), saved->tracks.end(), [](const auto& song) {
                    return std::any_of(song.tags.begin(), song.tags.end(), [](const auto& field) {
                        return catalog_field(field.name) && std::any_of(field.values.begin(), field.values.end(),
                            damaged_catalog_value);
                    });
                });
                if (unresolved) ++(*counts)[1];
                if (!changed) continue;
                progress.set_item(source.path.name.c_str());
                if (!store.save_scan(*saved)) { ++(*counts)[2]; continue; }
                ++(*counts)[0];
                const auto uri = media_uri(source);
                const auto stats = filesystem::g_get_stats2(uri.c_str(), stats2_legacy, abort).to_legacy();
                for (const auto& song : saved->tracks) {
                    metadb_handle_ptr handle;
                    metadb::get()->handle_create(handle, make_playable_location(uri.c_str(), song.subsong));
                    file_info_impl info;
                    if (handle->get_info(info)) merge_saved_tags(song, info, false);
                    else restore_info(song, info);
                    hints->emplace_back(handle, std::move(info), stats);
                    if (hints->size() >= 64) publish();
                }
            }
            publish();
        }, [counts](auto, bool aborted) {
            std::ofstream(data_directory() / L"catalog-repair.txt", std::ios::trunc)
                << (*counts)[0] << ' ' << (*counts)[1] << ' ' << (*counts)[2] << ' ' << aborted;
            console::formatter message;
            message << "foo_quark: 已补全 " << (*counts)[0] << " 个源文件，仍有 " << (*counts)[1] << " 项含损坏标签。";
        });
    threaded_process::g_run_modeless(job, threaded_process::flag_show_abort | threaded_process::flag_show_progress |
        threaded_process::flag_show_item | threaded_process::flag_show_delayed, core_api::get_main_window(), "修复夸克中文标签");
}

class MetadataCommands : public contextmenu_item_simple {
public:
    GUID get_parent() override { return contextmenu_groups::tagging; }
    unsigned get_num_items() override { return 6; }
    GUID get_item_guid(unsigned index) override {
        static constexpr GUID ids[] = {
            {0x559bb0e8,0x0c4c,0x445c,{0x99,0xf7,0x38,0xc0,0x07,0xc6,0xc7,0x5d}},
            {0xad2ae456,0x9a6d,0x4259,{0xab,0x74,0xdb,0xeb,0xef,0x29,0xbc,0x6f}},
            {0x09587b85,0x07eb,0x4ab6,{0x9c,0xca,0xec,0x1e,0xee,0x4e,0x94,0x59}},
            {0x7052fb25,0x3719,0x49a8,{0x95,0x49,0x12,0x69,0x2a,0x6a,0xe8,0xbe}},
            {0xe23ea37d,0x0232,0x4563,{0xbc,0xe0,0x51,0x26,0x97,0xc8,0xd4,0x87}},
            {0x07b7f051,0x2b1b,0x4a0d,{0x89,0xef,0x5a,0xe2,0x84,0xfa,0x8e,0x93}},
        };
        return ids[index];
    }
    void get_item_name(unsigned index, pfc::string_base& out) override {
        static constexpr const char* names[] = {"夸克：读取选中曲目信息", "夸克：刷新选中曲目信息",
            "夸克：扫描歌单缺失信息", "夸克：补扫缺失封面", "夸克：刷新专辑封面",
            "夸克：修复问号中文标签"};
        out = names[index];
    }
    bool get_item_description(unsigned, pfc::string_base& out) override {
        out = "使用现有解码器在后台读取夸克网盘曲目资料。";
        return true;
    }
    bool context_get_display(unsigned index, metadb_handle_list_cref tracks, pfc::string_base& out,
        unsigned&, const GUID&) override {
        for (const auto& track : tracks) {
            if (library::parse_track_uri(track->get_path())) { get_item_name(index, out); return true; }
        }
        return false;
    }
    void context_command(unsigned index, metadb_handle_list_cref selected, const GUID&) override {
        if (index >= 3) {
            if (index == 5) {
                repair_playlist_catalog(playlist_manager::get()->get_active_playlist());
                return;
            }
            artwork::scan_playlist(playlist_manager::get()->get_active_playlist(), index == 4, selected);
            return;
        }
        metadb_handle_list playlist;
        if (index == 2) {
            auto manager = playlist_manager::get();
            manager->activeplaylist_get_all_items(playlist);
        }
        metadb_handle_list handles(index == 2 ? playlist : selected);
        auto stats = std::make_shared<std::pair<std::size_t, std::size_t>>();
        auto job = threaded_process_callback_lambda::create({},
            [handles = std::move(handles), stats, force = index == 1](threaded_process_status& progress,
                    abort_callback& abort) {
                std::unordered_set<std::string> seen;
                t_size completed = 0;
                for (const auto& item : handles) {
                    abort.check();
                    progress.set_progress(++completed, handles.size());
                    const auto path = library::parse_track_uri(item->get_path());
                    if (!path || !seen.insert(path->account + "/" + path->fid).second) continue;
                    const auto track = music_library().find_track(path->account, path->fid);
                    if (!track) continue;
                    const auto saved = force ? std::nullopt : music_library().scan_snapshot(track->source);
                    if (saved && std::all_of(saved->tracks.begin(), saved->tracks.end(), [](const auto& song) {
                        return song.duration > 0 && std::any_of(song.tags.begin(), song.tags.end(), [](const auto& field) {
                            return _stricmp(field.name.c_str(), "title") == 0 &&
                                !field.values.empty() && !field.values.front().empty();
                        });
                    })) continue;
                    progress.set_item(track->source.path.name.c_str());
                    try {
                        scan_registered(track->source, abort, track->metadata.album, force);
                        ++stats->first;
                    } catch (const exception_aborted&) { throw; }
                    catch (const exception_io_net_credentials&) { ++stats->second; break; }
                    catch (const std::exception&) {
                        music_library().scan_failed(track->source, "unreadable");
                        ++stats->second;
                    }
                }
            }, [stats](auto, bool aborted) {
                if (aborted) return;
                const auto message = "已读取 " + std::to_string(stats->first) + " 个源文件。" +
                    (stats->second ? " 读取失败 " + std::to_string(stats->second) + " 项，可检查登录状态后重试。" : "");
                popup_message::g_show(message.c_str(), "夸克曲目信息");
            });
        threaded_process::g_run_modeless(job, threaded_process::flag_show_abort |
            threaded_process::flag_show_progress | threaded_process::flag_show_item |
            threaded_process::flag_show_delayed, core_api::get_main_window(), "扫描夸克曲目信息");
    }
};

static contextmenu_item_factory_t<MetadataCommands> metadata_commands;

} // namespace foo_quark::metadata
