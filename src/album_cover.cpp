#include "metadata.h"
#include "external_cover.h"

#include <foobar2000/SDK/album_art.h>

namespace foo_quark {
namespace {

std::optional<library::CoverAsset> cached_cover(const library::TrackPath& path) {
    const auto track = music_library().find_track(path.account, path.fid);
    if (!track) return {};
    if (auto image = music_library().cover(track->source)) return image;
    for (const auto& source : music_library().cue_dependencies(track->source))
        if (auto image = music_library().cover(source)) return image;
    return {};
}

using CoverSources = std::vector<std::pair<library::TrackPath, std::string>>;

class CoverOrigin : public album_art_path_list {
public:
    explicit CoverOrigin(std::string name) : name_(std::move(name)) {}
    const char* get_path(t_size index) const override { return index == 0 ? name_.c_str() : ""; }
    t_size get_count() const override { return 1; }
private:
    std::string name_;
};

class FrontCover : public album_art_extractor_instance_v2 {
public:
    explicit FrontCover(CoverSources sources) : sources_(std::move(sources)) {}

    album_art_data_ptr query(const GUID& what, abort_callback& abort) override {
        const auto [path, bytes] = load(what, abort);
        if (bytes.empty()) throw exception_album_art_not_found();
        return album_art_data_impl::g_create(bytes.data(), bytes.size());
    }

    album_art_path_list::ptr query_paths(const GUID& what, abort_callback& abort) override {
        auto [path, bytes] = load(what, abort);
        if (!path.empty()) return fb2k::service_new<CoverOrigin>(std::move(path));
        return fb2k::service_new<album_art_path_list_dummy>();
    }
private:
    std::pair<std::string, std::vector<std::uint8_t>> load(const GUID& what, abort_callback& abort) const {
        abort.check();
        if (what != album_art_ids::cover_front) return {};
        for (const auto& [path, album] : sources_) {
            auto bytes = artwork::front(path, album.c_str(), abort);
            if (bytes.empty()) if (auto embedded = cached_cover(path)) bytes = std::move(embedded->bytes);
            if (!bytes.empty()) return {library::make_track_uri(path), std::move(bytes)};
        }
        return {};
    }
    CoverSources sources_;
};

// The .qcue filename has no registered embedded-art extractor in the host.
// Make the persisted art available to callers of both art APIs.
class CloudCueCover : public album_art_extractor {
public:
    bool is_our_path(const char* raw, const char*) override {
        const auto path = library::parse_track_uri(raw);
        return path && path->name == "audio.qcue";
    }
    album_art_extractor_instance_ptr open(file_ptr, const char* raw, abort_callback& abort) override {
        abort.check();
        auto path = library::parse_track_uri(raw);
        if (!path) throw exception_album_art_not_found();
        return fb2k::service_new<FrontCover>(CoverSources{{std::move(*path), {}}});
    }
};

static service_factory_single_t<CloudCueCover> cloud_cue_cover;

class QuarkArtFallback : public album_art_fallback {
public:
    album_art_extractor_instance_v2::ptr open(metadb_handle_list_cref items,
        pfc::list_base_const_t<GUID> const&, abort_callback& abort) override {
        CoverSources sources;
        for (const auto& item : items) {
            abort.check();
            auto path = library::parse_track_uri(item->get_path());
            if (!path) continue;
            if (std::any_of(sources.begin(), sources.end(), [&](const auto& entry) {
                    return entry.first.account == path->account && entry.first.fid == path->fid;
                })) continue;
            file_info_impl info;
            item->get_info(info);
            const auto album = info.meta_get("album", 0);
            sources.emplace_back(std::move(*path), album ? album : "");
            if (sources.size() == 8) break;
        }
        return fb2k::service_new<FrontCover>(std::move(sources));
    }
};

static service_factory_single_t<QuarkArtFallback> quark_art_fallback;

} // namespace
} // namespace foo_quark
