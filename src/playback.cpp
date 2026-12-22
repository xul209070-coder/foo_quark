#include "playback.h"

namespace foo_quark {
namespace {

constexpr GUID playlist_marker = {0xe630bcbf, 0xf19c, 0x45d0, {0x89, 0xc4, 0xd5, 0x54, 0x2d, 0x3a, 0x31, 0xd0}};

t_size owned_playlist(playlist_manager_v2& manager) {
    for (t_size playlist = 0; playlist < manager.get_playlist_count(); ++playlist) {
        if (!manager.playlist_have_property(playlist, playlist_marker)) continue;
        bool owned = true;
        manager.playlist_enum_items(playlist, [&](t_size, const metadb_handle_ptr& item, bool) {
            owned = library::parse_track_uri(item->get_path()).has_value();
            return owned;
        }, pfc::bit_array_true());
        if (owned) return playlist;
    }
    return pfc_infinite;
}

}  // namespace

void play_entries(const std::vector<library::PlaylistEntry>& entries, std::size_t first) {
    if (first >= entries.size()) return;
    metadb_handle_list tracks;
    for (const auto& entry : entries) {
        metadb_handle_ptr item;
        const auto uri = media_uri(entry.track.source);
        metadb::get()->handle_create(item, make_playable_location(uri.c_str(), entry.subsong));
        tracks.add_item(item);
    }
    const auto manager = playlist_manager_v2::get();
    auto index = owned_playlist(*manager);
    if (index == pfc_infinite) {
        index = manager->create_playlist("夸克网盘 · 正在播放", pfc_infinite, pfc_infinite);
        if (index == pfc_infinite) throw exception_io("无法建立夸克播放列表。");
        pfc::array_t<std::uint8_t> marker;
        marker.set_size(1);
        marker[0] = 1;
        manager->playlist_set_property(index, playlist_marker, marker);
    }
    const auto previous = manager->playlist_get_item_count(index);
    const auto inserted = manager->playlist_insert_items(index, previous, tracks, pfc::bit_array_false());
    if (inserted == pfc_infinite) throw exception_io("无法将夸克曲目提交到播放器。");
    if (previous) {
        pfc::bit_array_bittable old_items(previous + entries.size());
        for (t_size item = 0; item < previous; ++item) old_items.set(item, true);
        if (!manager->playlist_remove_items(index, old_items)) {
            pfc::bit_array_bittable new_items(previous + entries.size());
            for (t_size item = 0; item < entries.size(); ++item) new_items.set(inserted + item, true);
            manager->playlist_remove_items(index, new_items);
            throw exception_io("夸克播放列表已锁定。");
        }
    }
    if (!manager->playlist_execute_default_action(index, first)) {
        throw exception_io("播放器无法启动夸克曲目。");
    }
}

void remove_playback_playlist() {
    const auto manager = playlist_manager_v2::get();
    const auto index = owned_playlist(*manager);
    if (index != pfc_infinite && !manager->remove_playlist(index)) {
        throw exception_io("播放器未能移除夸克播放列表。");
    }
}

class HistoryCollector : public playback_statistics_collector {
public:
    void on_item_played(metadb_handle_ptr item) override {
        const auto path = library::parse_track_uri(item->get_path());
        if (!path) return;
        try {
            music_library().record_play({path->account, path->fid, item->get_subsong_index()});
        } catch (const std::exception&) {
            console::print("foo_quark: 无法记录播放历史。");
        }
    }
};

static playback_statistics_collector_factory_t<HistoryCollector> history_collector;

}  // namespace foo_quark
