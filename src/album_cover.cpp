#include "metadata.h"

#include <foobar2000/SDK/album_art.h>

namespace foo_quark {
namespace {

class CachedFrontCover : public album_art_extractor_instance_v2 {
public:
    explicit CachedFrontCover(std::optional<library::CoverAsset> cover) : cover_(std::move(cover)) {}

    album_art_data_ptr query(const GUID& what, abort_callback& abort) override {
        abort.check();
        if (what != album_art_ids::cover_front || !cover_) throw exception_album_art_not_found();
        return album_art_data_impl::g_create(cover_->bytes.data(), cover_->bytes.size());
    }

    album_art_path_list::ptr query_paths(const GUID&, abort_callback& abort) override {
        abort.check();
        return fb2k::service_new<album_art_path_list_dummy>();
    }
private:
    std::optional<library::CoverAsset> cover_;
};

class QuarkArtFallback : public album_art_fallback {
public:
    album_art_extractor_instance_v2::ptr open(metadb_handle_list_cref items,
        pfc::list_base_const_t<GUID> const&, abort_callback& abort) override {
        for (const auto& item : items) {
            abort.check();
            const auto path = library::parse_track_uri(item->get_path());
            if (!path) continue;
            const auto track = music_library().find_track(path->account, path->fid);
            if (!track) continue;
            auto image = music_library().cover(track->source);
            if (image) return fb2k::service_new<CachedFrontCover>(std::move(image));
            for (const auto& source : music_library().cue_dependencies(track->source)) {
                image = music_library().cover(source);
                if (image) return fb2k::service_new<CachedFrontCover>(std::move(image));
            }
        }
        return fb2k::service_new<CachedFrontCover>(std::nullopt);
    }
};

static service_factory_single_t<QuarkArtFallback> quark_art_fallback;

} // namespace
} // namespace foo_quark
