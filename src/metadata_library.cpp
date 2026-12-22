#include "metadata.h"
#include "cue_text.h"
#include "audio_cache.h"
#include "vfs_diagnostics.h"

#include <mutex>
#include <unordered_set>

namespace foo_quark::metadata {

std::vector<Subsong> scan_registered(const library::Source& source, abort_callback& abort,
    std::string_view fallback_album, bool refresh_cover) {
    static std::timed_mutex scan_mutex;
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
        for (auto& track : tracks) {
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
        snapshot.tracks = tracks;
        return store.save_scan(snapshot);
    });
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

class MetadataCommands : public contextmenu_item_simple {
public:
    GUID get_parent() override { return contextmenu_groups::tagging; }
    unsigned get_num_items() override { return 3; }
    GUID get_item_guid(unsigned index) override {
        static constexpr GUID ids[] = {
            {0x559bb0e8,0x0c4c,0x445c,{0x99,0xf7,0x38,0xc0,0x07,0xc6,0xc7,0x5d}},
            {0xad2ae456,0x9a6d,0x4259,{0xab,0x74,0xdb,0xeb,0xef,0x29,0xbc,0x6f}},
            {0x09587b85,0x07eb,0x4ab6,{0x9c,0xca,0xec,0x1e,0xee,0x4e,0x94,0x59}},
        };
        return ids[index];
    }
    void get_item_name(unsigned index, pfc::string_base& out) override {
        static constexpr const char* names[] = {"夸克：读取选中曲目信息", "夸克：刷新选中曲目信息", "夸克：扫描歌单缺失信息"};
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
                    if (!track || (!force && music_library().scan_snapshot(track->source))) continue;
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
