#include "audio_cache.h"
#include "component.h"
#include "cue_text.h"
#include "music_download.h"

#include <fstream>
#include <nlohmann/json.hpp>

namespace foo_quark {
namespace {

using nlohmann::json;

class CacheProgress {
public:
    void start() {
        const auto panel = data_directory().parent_path() / L"foobox/script/foo_quark/cache-progress.js";
        if (!std::filesystem::is_regular_file(panel)) return;
        target_ = data_directory() / L"foobox-cache-progress.json";
        temporary_ = data_directory() / L"foobox-cache-progress.tmp";
        clear();
        timer_ = SetTimer(nullptr, 0, 550, on_timer);
    }

    void stop() {
        if (timer_) KillTimer(nullptr, timer_);
        timer_ = 0;
        clear();
    }

private:
    void update() {
        metadb_handle_ptr item;
        const auto player = playback_control::get();
        if (!player->is_playing() || !player->get_now_playing(item)) { clear(); return; }
        if (item_ != item) {
            const auto path = library::parse_track_uri(item->get_path());
            if (!path) { clear(); return; }
            const auto found = music_library().find_track(path->account, path->fid);
            if (!found || path->account != drive_client().account_id()) { clear(); return; }
            source_ = found->source;
            partial_track_ = item->get_subsong_index() != 0 || library::is_iso_filename(path->name);
            if (cue::is_cue_filename(source_.path.name)) {
                const auto dependencies = music_library().cue_dependencies(source_);
                // A multi-file CUE has no single byte axis for all of its media.
                if (dependencies.size() != 1) { clear(); return; }
                source_ = dependencies.front();
                partial_track_ = true;
            }
            probe_ = drive_client().open({source_.path.fid, static_cast<std::uint64_t>(source_.size),
                static_cast<std::uint64_t>(source_.modified)});
            item_ = item;
        }
        probe_->check_active();
        const auto resident = audio_cache().resident_ranges(source_, probe_->credential_generation());
        if (resident.empty()) {
            if (!last_.empty()) delete_snapshot();
            return;
        }
        auto ranges = json::array();
        std::uint64_t bytes = 0;
        for (const auto& [start, end] : resident) {
            bytes += end - start;
            ranges.push_back({start, end});
        }
        const auto position = music_download().read_position(source_);
        std::uint64_t continuous = 0;
        for (const auto& [start, end] : resident)
            if (start <= position && position < end) continuous = end - position;
        json value_fields{{"version", 1}, {"path", item->get_path()}, {"subsong", item->get_subsong_index()},
            {"size", source_.size}, {"bytes", bytes}, {"shared", partial_track_}, {"ranges", std::move(ranges)},
            {"continuous", continuous}};
        if (const auto next = upcoming_cache())
            value_fields["next"] = {{"bytes", next->resident}, {"size", next->size}, {"head", next->continuous}};
        const auto value = value_fields.dump();
        if (value == last_) return;
        std::ofstream out(temporary_, std::ios::binary | std::ios::trunc);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out << value;
        out.close();
        if (MoveFileExW(temporary_.c_str(), target_.c_str(), MOVEFILE_REPLACE_EXISTING)) last_ = value;
    }

    void delete_snapshot() {
        std::error_code ignored;
        std::filesystem::remove(target_, ignored);
        std::filesystem::remove(temporary_, ignored);
        last_.clear();
    }

    void clear() {
        item_.release();
        probe_.reset();
        if (!target_.empty()) delete_snapshot();
    }

    static void CALLBACK on_timer(HWND, UINT, UINT_PTR id, DWORD) noexcept {
        if (id != progress.timer_) return;
        try { progress.update(); }
        catch (...) { progress.clear(); }
    }

    UINT_PTR timer_ = 0;
    std::filesystem::path target_, temporary_;
    std::string last_;
    metadb_handle_ptr item_;
    library::Source source_;
    bool partial_track_ = false;
    std::unique_ptr<quark::Reader> probe_;
    static CacheProgress progress;
    friend class ProgressLifecycle;
};

CacheProgress CacheProgress::progress;

class ProgressLifecycle : public initquit {
public:
    void on_init() override {
        try { CacheProgress::progress.start(); }
        catch (const std::exception&) {}
    }
    void on_quit() override { CacheProgress::progress.stop(); }
};

static initquit_factory_t<ProgressLifecycle> progress_lifecycle;

} // namespace
} // namespace foo_quark
