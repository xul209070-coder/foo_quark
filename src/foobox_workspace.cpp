#include "foobox_workspace.h"
#include "browser_panel.h"
#include "cue_repair.h"
#include "external_cover.h"
#include "metadata.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <map>
#include <numeric>
#include <tuple>
#include <unordered_set>

namespace foo_quark::foobox {
namespace {

using nlohmann::json;
using library::Id;
using library::PlaylistProjection;

constexpr GUID legacy_property = {0xe630bcbf, 0xf19c, 0x45d0, {0x89, 0xc4, 0xd5, 0x54, 0x2d, 0x3a, 0x31, 0xd0}};
constexpr GUID list_property = {0x06efa89a, 0x7ce1, 0x4e23, {0x81, 0xf1, 0xfb, 0x94, 0xff, 0x8b, 0xdd, 0x20}};
constexpr Id empty_id = -1;

struct HostList {
    t_size index;
    Id id;
    std::string guid;
};

std::string stringify(const GUID& id) {
    wchar_t value[39]{};
    if (!StringFromGUID2(id, value, static_cast<int>(std::size(value)))) throw std::runtime_error("无法读取播放列表 GUID。");
    std::string result;
    for (const auto* ch = value; *ch; ++ch) result.push_back(static_cast<char>(*ch));
    return result;
}

std::vector<HostList> host_lists(playlist_manager_v5& manager) {
    std::vector<HostList> result;
    for (t_size index = 0; index < manager.get_playlist_count(); ++index) {
        Id id = 0;
        if (manager.playlist_get_property_int(index, list_property, id) && (id > 0 || id == empty_id)) {
            result.push_back({index, id, stringify(manager.playlist_get_guid(index))});
        } else if (manager.playlist_have_property(index, legacy_property)) {
            metadb_handle_list tracks;
            manager.playlist_get_all_items(index, tracks);
            bool cloud = true;
            for (const auto& track : tracks) {
                if (!library::parse_track_uri(track->get_path())) { cloud = false; break; }
            }
            if (cloud) result.push_back({index, 0, stringify(manager.playlist_get_guid(index))});
        }
    }
    return result;
}

t_size make_host_list(playlist_manager_v5& manager, Id id, const char* name) {
    const auto index = manager.create_playlist(name, pfc_infinite, pfc_infinite);
    if (index == pfc_infinite) throw std::runtime_error("无法创建宿主播放列表。");
    manager.playlist_set_property_int(index, list_property, id);
    return index;
}

std::optional<library::TrackRef> ref_for(const metadb_handle_ptr& item) {
    const auto path = library::parse_track_uri(item->get_path());
    if (!path || library::is_cue_alias(path->name)) return {};
    return library::TrackRef{path->account, path->fid, item->get_subsong_index()};
}

metadb_handle_ptr handle_for(const library::TrackRef& ref) {
    const auto track = music_library().find_track(ref.account, ref.fid);
    if (!track) throw std::runtime_error("找不到夸克曲目资料。");
    const auto uri = media_uri(track->source);
    metadb_handle_ptr handle;
    metadb::get()->handle_create(handle, make_playable_location(uri.c_str(), ref.subsong));
    return handle;
}

void update_items(playlist_manager_v5& manager, t_size index, const std::vector<library::TrackRef>& desired) {
    metadb_handle_list previous;
    manager.playlist_get_all_items(index, previous);
    t_size prefix = 0;
    while (prefix < previous.size() && prefix < desired.size() && ref_for(previous[prefix]) == desired[prefix]) ++prefix;
    t_size suffix = 0;
    while (suffix < previous.size() - prefix && suffix < desired.size() - prefix &&
        ref_for(previous[previous.size() - 1 - suffix]) == desired[desired.size() - 1 - suffix]) ++suffix;
    metadb_handle_list inserted;
    for (t_size row = prefix; row < desired.size() - suffix; ++row) inserted.add_item(handle_for(desired[row]));
    const auto remove_end = previous.size() - suffix;
    if (prefix < remove_end) {
        pfc::bit_array_bittable remove(previous.size());
        for (t_size row = prefix; row < remove_end; ++row) remove.set(row, true);
        if (!manager.playlist_remove_items(index, remove)) throw std::runtime_error("无法更新已锁定的夸克播放列表。");
    }
    // Keep the batches bounded and confirm each insert. Some host add paths can
    // report a position while filtering all of the requested handles.
    for (t_size start = 0; start < inserted.size();) {
        metadb_handle_list batch;
        for (t_size end = (std::min)(inserted.size(), start + 256); start < end; ++start)
            batch.add_item(inserted[start]);
        const auto before = manager.playlist_get_item_count(index);
        const auto position = prefix + start - batch.size();
        if (manager.playlist_insert_items(index, position, batch, pfc::bit_array_false()) == pfc_infinite ||
            manager.playlist_get_item_count(index) != before + batch.size()) {
            throw std::runtime_error("宿主未完整接收夸克曲目，已保留 SQLite 歌单。");
        }
    }
}

void reorder_albums(playlist_manager_v5& manager, t_size index) {
    metadb_handle_list items;
    manager.playlist_get_all_items(index, items);
    using SortKey = std::tuple<t_size, unsigned, unsigned>;
    std::vector<SortKey> keys;
    keys.reserve(items.size());
    std::map<std::tuple<bool, std::string, std::string>, t_size> albums;
    for (t_size i = 0; i < items.size(); ++i) {
        file_info_impl info;
        items[i]->get_info(info);
        const auto tag = [&](const char* name) -> std::string_view {
            const char* value = info.meta_get(name, 0);
            return value ? std::string_view(value) : std::string_view{};
        };
        const auto number = [&](const char* name, unsigned fallback) {
            const auto text = tag(name);
            if (text.empty()) return fallback;
            unsigned value = 0;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
            return parsed.ec == std::errc{} && value ? value : fallback;
        };
        auto artist = tag("album artist");
        if (artist.empty()) artist = tag("albumartist");
        const std::string_view path = items[i]->get_path();
        const bool cue_without_album_artist = artist.empty() && path.ends_with("/audio.qcue");
        if (cue_without_album_artist) artist = path;
        else if (artist.empty()) artist = tag("artist");
        const auto album = tag("album");
        auto group = i;
        if (cue_without_album_artist || !album.empty())
            group = albums.try_emplace({cue_without_album_artist, std::string(artist),
                cue_without_album_artist ? std::string{} : std::string(album)}, i).first->second;
        keys.emplace_back(group, number("discnumber", 1),
            number("tracknumber", items[i]->get_subsong_index() ? items[i]->get_subsong_index() : UINT_MAX));
    }
    std::vector<t_size> order(items.size());
    std::iota(order.begin(), order.end(), t_size{0});
    std::stable_sort(order.begin(), order.end(), [&](t_size a, t_size b) { return keys[a] < keys[b]; });
    if (std::is_sorted(order.begin(), order.end())) return;
    manager.playlist_undo_backup(index);
    if (!manager.playlist_reorder_items(index, order.data(), order.size()))
        throw std::runtime_error("无法调整已锁定的夸克播放列表。");
}

void restore_cached_tags(const std::vector<PlaylistProjection>& lists) {
    std::unordered_set<std::string> seen;
    std::unordered_map<std::string, std::optional<library::ScanSnapshot>> snapshots;
    auto hints = metadb_hint_list_v3::create();
    for (const auto& list : lists) {
        for (const auto& entry : music_library().playlist_entries(list.id)) {
            const auto& track = entry.track;
            const auto uri = media_uri(track.source);
            const auto key = uri + '#' + std::to_string(entry.subsong);
            if (!seen.insert(key).second) continue;
            metadb_handle_ptr handle;
            metadb::get()->handle_create(handle, make_playable_location(uri.c_str(), entry.subsong));
            file_info_impl info;
            auto stats = handle->get_filestats();
            auto snapshot = snapshots.find(uri);
            if (snapshot == snapshots.end()) {
                auto saved = music_library().scan_snapshot(track.source);
                if (saved) metadata::complete_cue_catalog(*saved);
                snapshot = snapshots.emplace(uri, std::move(saved)).first;
            }
            if (snapshot->second) {
                const auto& tracks = snapshot->second->tracks;
                const auto found = std::find_if(tracks.begin(), tracks.end(), [&](const auto& scanned) {
                    return scanned.subsong == entry.subsong;
                });
                if (found != tracks.end()) {
                    if (!handle->get_info(info)) metadata::restore_info(*found, info);
                    else metadata::merge_saved_tags(*found, info, uri.ends_with(".qcue"));
                    if (uri.ends_with(".qcue")) info.info_remove("referenced_file");
                    try {
                        stats = filesystem::g_get_stats2(uri.c_str(), stats2_legacy, fb2k::noAbort).to_legacy();
                    } catch (const exception_io&) {}
                    hints->add_hint_forced(handle, info, stats, true);
                    continue;
                }
            }
            handle->get_info(info);
            const bool cleaned = uri.ends_with(".qcue") && info.info_remove("referenced_file");
            if (info.meta_exists("title")) {
                if (cleaned) hints->add_hint_forced(handle, info, stats, false);
                continue;
            }
            if (!track.metadata.title.empty()) info.meta_set("title", track.metadata.title.c_str());
            else info.meta_set("title", track.source.path.name.c_str());
            if (!track.metadata.artist.empty()) info.meta_set("artist", track.metadata.artist.c_str());
            if (!track.metadata.album.empty()) info.meta_set("album", track.metadata.album.c_str());
            hints->add_hint_forced(handle, info, stats, false);
        }
    }
    hints->on_done();
}

void write_snapshot(const json& snapshot) {
    const auto directory = data_directory();
    std::filesystem::create_directories(directory);
    const auto target = directory / L"foobox-workspace.json";
    const auto temporary = directory / L"foobox-workspace.tmp";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output << snapshot.dump();
    output.close();
    if (!MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        throw std::runtime_error("无法发布夸克工作区状态。");
    }
}

class WorkspaceBridge {
public:
    void start() {
        if (!enabled()) return;
        active_ = true;
        try {
            restore_cached_tags(music_library().playlist_projection());
            refresh();
        }
        catch (...) { active_ = false; throw; }
    }

    void stop() {
        if (!active_) return;
        flush();
        active_ = false;
    }

    void detach() {
        flush();
        pfc::vartoggle_t<bool> guard(reconciling_, true);
        const auto manager = playlist_manager_v5::get();
        const auto hosts = host_lists(*manager);
        for (auto it = hosts.rbegin(); it != hosts.rend(); ++it) {
            if (it->id == 0) continue;
            if (!manager->remove_playlist(it->index)) throw std::runtime_error("夸克播放列表已锁定，无法移除。");
        }
        active_ = false;
        write_snapshot({{"version", 1}, {"enabled", false}, {"cloud", json::array()}, {"hidden", json::array()}});
    }

    void changed(t_size index = pfc_infinite) {
        if (!active_ || reconciling_) return;
        if (index != pfc_infinite) {
            Id id = 0;
            if (!playlist_manager_v5::get()->playlist_get_property_int(index, list_property, id) || id <= 0) return;
        }
        dirty_ = true;
        if (queued_) return;
        queued_ = true;
        fb2k::inMainThread([this] {
            queued_ = false;
            try { flush(); }
            catch (const std::exception& error) { console::print((std::string("foo_quark: ") + error.what()).c_str()); }
        });
    }

    void flush() {
        if (!active_ || !dirty_ || reconciling_) return;
        auto manager = playlist_manager_v5::get();
        const auto hosts = host_lists(*manager);
        std::vector<PlaylistProjection> edited;
        std::vector<t_size> invalid;
        for (const auto& host : hosts) {
            if (host.id <= 0) continue;
            const auto known = std::find_if(baseline_.begin(), baseline_.end(), [&](const auto& item) { return item.id == host.id; });
            if (known == baseline_.end()) continue;
            if (std::any_of(edited.begin(), edited.end(), [&](const auto& item) { return item.id == host.id; })) continue;
            pfc::string8 name;
            manager->playlist_get_name(host.index, name);
            auto& list = edited.emplace_back(PlaylistProjection{host.id, name.c_str(), {}});
            metadb_handle_list contents;
            manager->playlist_get_all_items(host.index, contents);
            for (const auto& item : contents) {
                auto ref = ref_for(item);
                if (ref) list.tracks.push_back(std::move(*ref));
            }
            if (list.tracks.size() != contents.size()) invalid.push_back(host.index);
        }
        if (edited != baseline_) {
            if (!music_library().sync_playlist_projection(baseline_, edited, &baseline_)) {
                throw std::runtime_error("夸克列表仍有待保存的修改，请完成当前导入后重试。");
            }
        }
        dirty_ = false;
        if (!invalid.empty() || hosts.size() < baseline_.size() + 1) refresh();
        else publish();
    }

    void refresh() {
        if (!active_ || reconciling_) return;
        pfc::vartoggle_t<bool> guard(reconciling_, true);
        auto manager = playlist_manager_v5::get();
        auto desired = music_library().playlist_projection();
        auto hosts = host_lists(*manager);
        std::unordered_set<Id> kept;
        for (auto it = hosts.rbegin(); it != hosts.rend(); ++it) {
            if (it->id <= 0) continue;
            const bool wanted = std::any_of(desired.begin(), desired.end(), [&](const auto& item) { return item.id == it->id; });
            if ((!wanted || !kept.insert(it->id).second) && !manager->remove_playlist(it->index)) {
                throw std::runtime_error("无法移除已锁定的夸克播放列表。");
            }
        }
        hosts = host_lists(*manager);
        if (std::none_of(hosts.begin(), hosts.end(), [](const auto& row) { return row.id == empty_id; })) {
            make_host_list(*manager, empty_id, "夸克网盘");
        }
        for (const auto& list : desired) {
            const auto match = std::find_if(hosts.begin(), hosts.end(), [&](const auto& item) { return item.id == list.id; });
            const auto index = match == hosts.end() ? make_host_list(*manager, list.id, list.name.c_str()) : match->index;
            pfc::string8 name;
            manager->playlist_get_name(index, name);
            if (list.name != name.c_str()) manager->playlist_rename(index, list.name.c_str(), pfc_infinite);
            update_items(*manager, index, list.tracks);

        }
        hosts = host_lists(*manager);
        std::vector<t_size> cloud_indices;
        for (const auto& host : hosts) if (host.id > 0) cloud_indices.push_back(host.index);
        if (cloud_indices.size() == desired.size()) {
            std::vector<t_size> order(manager->get_playlist_count());
            for (t_size i = 0; i < order.size(); ++i) order[i] = i;
            bool moving = false;
            for (std::size_t i = 0; i < desired.size(); ++i) {
                const auto match = std::find_if(hosts.begin(), hosts.end(), [&](const auto& item) { return item.id == desired[i].id; });
                order[cloud_indices[i]] = match->index;
                moving |= cloud_indices[i] != match->index;
            }
            if (moving) manager->reorder(order.data(), order.size());
        }
        baseline_ = std::move(desired);
        dirty_ = false;
        publish();
    }

    void command(const std::function<void(Id)>& browse) {
        if (!active_) start();
        if (!active_) throw std::runtime_error("请先安装 foobox 工作区适配脚本。");
        auto file = data_directory() / L"foobox-command.json";
        if (!std::filesystem::is_regular_file(file) || std::filesystem::file_size(file) > 65536) return;
        std::ifstream input(file, std::ios::binary);
        auto request = json::parse(input, nullptr, false);
        input.close();
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
        if (!request.is_object() || request.value("version", 0) != 1) return;
        nonce_ = request.value("nonce", std::string{});
        if (nonce_.empty() || nonce_.size() > 128) return;
        selected_.clear();
        error_.clear();
        try {
            const auto op = request.value("op", std::string{});
            if (op != "dock_browser" && op != "hide_browser" && op != "theme_browser") flush();
            const auto resolve = [&](const std::string& guid) {
                const auto match = std::find_if(hosts_.begin(), hosts_.end(), [&](const auto& host) { return host.guid == guid && host.id > 0; });
                if (match == hosts_.end()) throw std::runtime_error("所选播放列表已不存在。");
                return match->id;
            };
            Id selection = 0;
            if (op == "browse") {
                const auto guid = request.value("guid", std::string{});
                browse(guid.empty() ? 0 : resolve(guid));
            } else if (op == "dock_browser" || op == "hide_browser") {
                auto parent = reinterpret_cast<HWND>(request.at("hwnd").get<std::uintptr_t>());
                if (op == "hide_browser") undock_browser(parent);
                else dock_browser(parent, request.at("width").get<int>(), request.value("viewport_width", 0),
                    reinterpret_cast<HWND>(request.value("manager_hwnd", std::uintptr_t{})));
            } else if (op == "theme_browser") {
                const auto parent = reinterpret_cast<HWND>(request.at("hwnd").get<std::uintptr_t>());
                const auto color = [&](const char* key) {
                    const auto value = request.at(key).get<std::uint32_t>();
                    return RGB((value >> 16) & 255, (value >> 8) & 255, value & 255);
                };
                theme_browser(parent, color("bg"), color("text"), color("accent"), color("selected"),
                    request.at("font").get<std::string>(), request.at("points").get<int>());
            } else if (op == "rating") {
                const auto path = request.at("path").get<std::string>();
                const auto ref = library::parse_track_uri(path);
                if (!ref || library::is_cue_alias(ref->name)) throw std::runtime_error("只能为夸克曲目设置本地评分。");
                const library::TrackRef track{ref->account, ref->fid, request.at("subsong").get<std::uint32_t>()};
                music_library().set_rating(track, request.at("stars").get<unsigned>());
                metadb_io::get()->dispatch_refresh(handle_for(track));
            } else if (op == "cover_scan" || op == "cover_refresh" || op == "repair_cue" || op == "repair_catalog") {
                const auto guid = request.at("guid").get<std::string>();
                selection = resolve(guid);
                if (op == "repair_cue") repair_whole_cues(selection, request.at("fids").get<std::vector<std::string>>());
                else if (op == "repair_catalog") metadata::repair_playlist_catalog(selection);
                else {
                    const auto hit = std::find_if(hosts_.begin(), hosts_.end(), [&](const auto& host) { return host.guid == guid; });
                    metadb_handle_list selected;
                    playlist_manager::get()->playlist_get_selected_items(hit->index, selected);
                    artwork::scan_playlist(hit->index, op == "cover_refresh", selected);
                }
            } else if (op == "sort_album") {
                const auto guid = request.at("guid").get<std::string>();
                selection = resolve(guid);
                const auto hit = std::find_if(hosts_.begin(), hosts_.end(), [&](const auto& host) { return host.guid == guid; });
                reorder_albums(*playlist_manager_v5::get(), hit->index);
                flush();
            } else {
                auto edited = baseline_;
                if (op == "create") {
                    edited.push_back({-1, request.at("name").get<std::string>(), {}});
                } else if (op == "rename") {
                    selection = resolve(request.at("guid").get<std::string>());
                    for (auto& list : edited) if (list.id == selection) list.name = request.at("name").get<std::string>();
                } else if (op == "remove" || op == "reorder") {
                    std::vector<Id> ids;
                    for (const auto& guid : request.at("guids")) ids.push_back(resolve(guid.get<std::string>()));
                    if (op == "remove") {
                        std::erase_if(edited, [&](const auto& item) { return std::find(ids.begin(), ids.end(), item.id) != ids.end(); });
                    } else {
                        if (ids.size() != edited.size() || std::unordered_set<Id>(ids.begin(), ids.end()).size() != ids.size()) {
                            throw std::runtime_error("夸克列表已变化，请重试排序。");
                        }
                        std::sort(edited.begin(), edited.end(), [&](const auto& left, const auto& right) {
                            return std::find(ids.begin(), ids.end(), left.id) < std::find(ids.begin(), ids.end(), right.id);
                        });
                    }
                } else throw std::runtime_error("不支持的工作区操作。");
                std::vector<PlaylistProjection> saved;
                if (!music_library().sync_playlist_projection(baseline_, edited, &saved)) {
                    throw std::runtime_error("夸克列表已变化，请重试。");
                }
                if (op == "create") selection = saved.back().id;
                refresh();
            }
            if (selection) {
                for (const auto& host : hosts_) if (host.id == selection) selected_ = host.guid;
            }
        } catch (const std::exception& error) {
            error_ = error.what();
        }
        publish();
    }

private:
    void publish() {
        hosts_ = host_lists(*playlist_manager_v5::get());
        auto cloud = json::array();
        auto hidden = json::array();
        std::string empty;
        for (const auto& host : hosts_) {
            if (host.id > 0) cloud.push_back(host.guid);
            else if (host.id == empty_id) empty = host.guid;
            else hidden.push_back(host.guid);
        }
        write_snapshot({{"version", 1}, {"enabled", true}, {"cloud", cloud}, {"hidden", hidden}, {"empty", empty},
            {"nonce", nonce_}, {"selected", selected_}, {"error", error_}});
    }

    bool active_ = false;
    bool reconciling_ = false;
    bool queued_ = false;
    bool dirty_ = false;
    std::vector<PlaylistProjection> baseline_;
    std::vector<HostList> hosts_;
    std::string nonce_, selected_, error_;
};

WorkspaceBridge bridge;

class BridgeCallbacks : public playlist_callback_impl_base {
    static constexpr unsigned flags = flag_on_items_added | flag_on_items_reordered | flag_on_items_removed |
        flag_on_items_replaced | flag_on_playlist_renamed | flag_on_playlists_removed | flag_on_playlists_reorder;
public:
    BridgeCallbacks() : playlist_callback_impl_base(flags) {}
    void on_items_added(t_size list, t_size, metadb_handle_list_cref, const bit_array&) override { bridge.changed(list); }
    void on_items_reordered(t_size list, const t_size*, t_size) override { bridge.changed(list); }
    void on_items_removed(t_size list, const bit_array&, t_size, t_size) override { bridge.changed(list); }
    void on_items_replaced(t_size list, const bit_array&, const pfc::list_base_const_t<t_on_items_replaced_entry>&) override { bridge.changed(list); }
    void on_playlist_renamed(t_size list, const char*, t_size) override { bridge.changed(list); }
    void on_playlists_removed(const bit_array&, t_size, t_size) override { bridge.changed(); }
    void on_playlists_reorder(const t_size*, t_size) override { bridge.changed(); }
};

class BridgeLifecycle : public initquit {
public:
    void on_init() override {
        fb2k::inMainThread([] {
            try {
                if (!enabled()) return;
                bridge.start();
                callbacks_ = std::make_unique<BridgeCallbacks>();
            } catch (const std::exception& error) { console::print((std::string("foo_quark: ") + error.what()).c_str()); }
        });
    }
    void on_quit() override {
        callbacks_.reset();
        try { bridge.stop(); }
        catch (const std::exception& error) { console::print((std::string("foo_quark: ") + error.what()).c_str()); }
    }
private:
    static inline std::unique_ptr<BridgeCallbacks> callbacks_;
};

class RatingField : public metadb_display_field_provider {
public:
    t_uint32 get_field_count() override { return 1; }
    void get_field_name(t_uint32, pfc::string_base& out) override { out = "foo_quark_rating"; }
    bool process_field(t_uint32, metadb_handle* item, titleformat_text_out* out) override {
        const auto path = library::parse_track_uri(item->get_path());
        if (!path) return false;
        try {
            const auto stars = music_library().rating({path->account, path->fid, item->get_subsong_index()});
            const char text = static_cast<char>('0' + stars);
            out->write(titleformat_inputtypes::meta, &text, 1);
            return true;
        } catch (const std::exception&) { return false; }
    }
};

static initquit_factory_t<BridgeLifecycle> lifecycle;
static service_factory_single_t<RatingField> rating_field;

}  // namespace

bool enabled() {
    const auto flag = data_directory().parent_path() / L"foobox" / L"script" / L"foo_quark" / L"manager.js";
    std::error_code ignored;
    return std::filesystem::is_regular_file(flag, ignored);
}

void flush_edits() { bridge.flush(); }
void refresh() { bridge.refresh(); }
void detach() { bridge.detach(); }
void apply_command(const std::function<void(Id)>& browse) { bridge.command(browse); }

}  // namespace foo_quark::foobox
