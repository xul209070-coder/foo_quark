#include "audio_cache.h"
#include "component.h"
#include "cue_text.h"
#include "music_download.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace foo_quark {

MusicDownload& music_download() {
    static MusicDownload download(drive_client(), audio_cache());
    return download;
}

static cfg_uint configured_mode({0x11046849,0x96f4,0x48c6,{0xb2,0xb8,0x73,0x8f,0xfa,0x31,0xe5,0x68}}, 0);

void configure_music_download(NetworkMode mode) {
    music_download().set_mode(mode);
    if (mode == NetworkMode::original) audio_cache().retain({});
    configured_mode = static_cast<unsigned>(mode);
}

namespace {

using namespace std::chrono_literals;

struct TracksToPrefetch {
    library::TrackPath current;
    std::optional<library::TrackPath> next;
    std::vector<library::TrackPath> later;
};

std::optional<library::Source> lookup(const library::TrackPath& path, bool resolve_cue = false) {
    if (path.account != drive_client().account_id()) return std::nullopt;
    auto track = music_library().find_track(path.account, path.fid);
    if (track && resolve_cue && cue::is_cue_filename(track->source.path.name)) {
        auto sources = music_library().cue_dependencies(track->source);
        return sources.size() == 1 ? std::optional<library::Source>(std::move(sources.front())) : std::nullopt;
    }
    return track ? std::optional<library::Source>(std::move(track->source)) : std::nullopt;
}

void load_range(const library::Source& source, std::uint64_t start, std::uint64_t end,
    const quark::Cancel& cancel) {
    if (start >= end || cancel()) return;
    auto& cache = audio_cache();
    // Use one scratch buffer and at most one speculative HTTP reader.
    std::array<std::byte, AudioCache::block_bytes> bytes;
    auto reader = drive_client().open({source.path.fid, static_cast<std::uint64_t>(source.size),
        static_cast<std::uint64_t>(source.modified)});
    const auto busy_or_cancelled = [&] { return cache.foreground_busy() || cancel(); };
    while (start < end && !cancel() && cache.limit_bytes() != 0) {
        if (cache.foreground_busy()) {
            std::this_thread::sleep_for(25ms);
            continue;
        }
        try {
            const auto count = static_cast<std::size_t>((std::min)(end - start,
                static_cast<std::uint64_t>(bytes.size())));
            start += cache.prefetch(source, *reader, start, bytes.data(), count, busy_or_cancelled);
        } catch (const quark::Error& error) {
            if (error.kind() != quark::ErrorKind::cancelled || cancel()) throw;
            // A playback or tag read preempted the speculative request.
            reader->reset();
            reader->check_active(cancel);
            std::this_thread::sleep_for(80ms);
        }
    }
}

void load_tracks(const TracksToPrefetch& tracks, const quark::Cancel& cancel) {
    const auto limit = audio_cache().limit_bytes();
    if (limit == 0 || cancel()) return;
    const auto mode = music_download().mode();
    const auto current = lookup(tracks.current, mode != NetworkMode::original);
    const auto next = tracks.next ? lookup(*tracks.next, mode != NetworkMode::original) : std::nullopt;
    // Leave room for index overhead and unscheduled reads near the playback position.
    const auto budget = static_cast<std::uint64_t>(limit - limit / 16);
    constexpr std::uint64_t next_head = 2 * AudioCache::mib;
    const auto next_size = next ? static_cast<std::uint64_t>(next->size) : 0;
    const auto prefix = (std::min)({next_size, next_head, budget / 4});
    if (mode != NetworkMode::original && limit >= AudioCache::mib) {
        auto& engine = music_download();
        const auto warm = [&](const library::Source& source, std::uint64_t start, std::uint64_t end) {
            if (start < end && !cancel() && !engine.warm(source, start, end, cancel))
                load_range(source, start, end, cancel);
        };
        std::vector<library::Source> retained;
        if (current) retained.push_back(*current);
        if (next) retained.push_back(*next);
        audio_cache().retain(std::move(retained));
        const auto used = current ? static_cast<std::uint64_t>(current->size) : 0;
        const auto full = used <= budget - prefix;
        const auto current_goal = full ? used : (std::min)(budget / 2, std::uint64_t(24 * AudioCache::mib));
        const auto head = (std::min)(next_head, current_goal);
        if (current) warm(*current, 0, head);
        const bool shared = current && next && current->path.fid == next->path.fid;
        if (next && !shared) warm(*next, 0, prefix);
        if (current) warm(*current, head, current_goal);
        if (!full) return;
        auto remaining = budget - used;
        if (next && !shared) {
            if (next_size > remaining) return;
            warm(*next, prefix, next_size);
            remaining -= next_size;
        }
        for (const auto& path : tracks.later) {
            if (cancel()) return;
            const auto source = lookup(path, true);
            if (!source || (current && current->path.fid == source->path.fid) ||
                (next && next->path.fid == source->path.fid)) continue;
            const auto size = static_cast<std::uint64_t>(source->size);
            if (size > remaining) break;
            warm(*source, 0, size);
            remaining -= size;
        }
        return;
    }
    if (next) load_range(*next, 0, prefix, cancel);

    const auto current_size = current ? static_cast<std::uint64_t>(current->size) : 0;
    constexpr std::uint64_t large_file_head = 8 * AudioCache::mib;
    const auto current_budget = budget - prefix;
    const auto current_end = current_size <= current_budget ? current_size :
        (std::min)(current_budget, large_file_head);
    if (current) load_range(*current, 0, current_end, cancel);

    if (next && next_size <= budget - current_end) load_range(*next, prefix, next_size, cancel);
}

class PrefetchQueue final : public std::enable_shared_from_this<PrefetchQueue> {
public:
    void cancel() {
        const std::lock_guard lock(mutex_);
        ++revision_;
        next_.reset();
    }

    void submit(TracksToPrefetch tracks) {
        const std::lock_guard lock(mutex_);
        if (stopped_) return;
        ++revision_;
        next_ = std::move(tracks);
        if (running_) return;
        running_ = true;
        try {
            auto& abort = fb2k::mainAborter();
            fb2k::splitTask([self = shared_from_this(), &abort] { self->run(abort); });
        } catch (...) {
            running_ = false;
            next_.reset();
            throw;
        }
    }

    void stop() {
        const std::lock_guard lock(mutex_);
        stopped_ = true;
        ++revision_;
        next_.reset();
    }

private:
    void run(abort_callback& abort) {
        for (;;) {
            std::optional<TracksToPrefetch> job;
            std::uint64_t revision;
            {
                const std::lock_guard lock(mutex_);
                if (!next_) {
                    running_ = false;
                    return;
                }
                revision = revision_;
                job = std::move(next_);
                next_.reset();
            }
            try {
                load_tracks(*job, [&] { return revision_ != revision || abort.is_aborting(); });
            } catch (...) {
                // Speculative I/O can fail independently of playback.
            }
        }
    }

    std::mutex mutex_;
    std::atomic<std::uint64_t> revision_{0};
    std::optional<TracksToPrefetch> next_;
    bool running_ = false;
    bool stopped_ = false;
};

std::shared_ptr<PrefetchQueue>& queue() {
    static auto value = std::make_shared<PrefetchQueue>();
    return value;
}

std::optional<library::TrackPath> adjacent_track(const metadb_handle_ptr& item, t_size distance = 1) {
    const auto order = playlist_manager::get();
    if (order->playback_order_get_active() != 0 || order->queue_is_active() ||
        play_control::get()->get_stop_after_current()) return std::nullopt;
    t_size playlist = 0, index = 0;
    if (!order->get_playing_item_location(&playlist, &index)) return std::nullopt;
    const auto count = order->playlist_get_item_count(playlist);
    if (index >= count || distance >= count - index) return std::nullopt;
    metadb_handle_ptr playing, next;
    if (!order->playlist_get_item_handle(playing, playlist, index) || playing != item ||
        !order->playlist_get_item_handle(next, playlist, index + distance)) return std::nullopt;
    return library::parse_track_uri(next->get_path());
}

class TrackPrefetch : public play_callback_static {
public:
    unsigned get_flags() override {
        return flag_on_playback_new_track | flag_on_playback_stop | flag_on_playback_starting | flag_on_playback_time;
    }

    void on_playback_starting(play_control::t_track_command, bool) noexcept override {
        try {
            note_network_starting(play_control::get()->is_playing());
            if (music_download().mode() == NetworkMode::original) cancel();
        } catch (...) {}
    }
    void on_playback_stop(play_control::t_stop_reason) noexcept override {
        plan_key_.clear();
        cancel();
        audio_cache().retain({});
        try { music_download().cancel_rolling(); } catch (...) {}
    }
    void on_playback_new_track(metadb_handle_ptr item) noexcept override {
        try {
            note_network_track(library::parse_track_uri(item->get_path()).has_value());
            plan_key_.clear();
            if (music_download().mode() == NetworkMode::original) queue()->cancel();
            schedule(std::move(item));
        } catch (...) {}
    }
    void on_playback_seek(double) noexcept override {}
    void on_playback_pause(bool) noexcept override {}
    void on_playback_edited(metadb_handle_ptr) noexcept override {}
    void on_playback_dynamic_info(const file_info&) noexcept override {}
    void on_playback_dynamic_info_track(const file_info&) noexcept override {}
    void on_playback_time(double) noexcept override {
        try {
            if (music_download().mode() == NetworkMode::original) return;
            metadb_handle_ptr now;
            if (play_control::get()->get_now_playing(now)) schedule(std::move(now));
        } catch (...) {}
    }
    void on_volume_change(float) noexcept override {}

private:
    void schedule(metadb_handle_ptr item) {
        auto current = library::parse_track_uri(item->get_path());
        if (!current || audio_cache().limit_bytes() == 0) { cancel(); return; }
        fb2k::inMainThread([this, item = std::move(item), current = std::move(*current)]() mutable {
            try {
                metadb_handle_ptr now;
                if (!play_control::get()->get_now_playing(now) || now != item) return;
                auto next = adjacent_track(item);
                if (next && next->account == current.account && next->fid == current.fid) next.reset();
                std::vector<library::TrackPath> later;
                if (music_download().mode() == NetworkMode::high && next) {
                    for (t_size n = 2; n <= 3; ++n) {
                        if (auto path = adjacent_track(item, n)) later.push_back(std::move(*path));
                        else break;
                    }
                }
                std::string key = std::to_string(static_cast<unsigned>(music_download().mode())) +
                    '/' + current.fid + '/' + (next ? next->fid : "");
                for (const auto& path : later) key += '/' + path.fid;
                if (plan_key_ == key) return;
                queue()->submit({std::move(current), std::move(next), std::move(later)});
                plan_key_ = std::move(key);
            } catch (...) {
                // A track may vanish between a callback and the queued check.
            }
        });
    }
    static void cancel() noexcept {
        try { queue()->cancel(); } catch (...) {}
    }
    std::string plan_key_;
};

class CacheLifecycle : public initquit {
public:
    void on_init() override {
        try {
            audio_cache().set_limit_mib(music_library().state().cache_mib);
            const auto mode = static_cast<unsigned>(configured_mode);
            music_download().set_mode(mode <= 2 ? static_cast<NetworkMode>(mode) : NetworkMode::original);
            start_music_diagnostics();
        } catch (const std::exception&) {
            console::print("foo_quark: 未能读取音频缓存设置。");
        }
    }
    void on_quit() override {
        queue()->stop();
        stop_music_diagnostics();
        music_download().stop();
        audio_cache().stop();
    }
};

static play_callback_static_factory_t<TrackPrefetch> track_prefetch;
static initquit_factory_t<CacheLifecycle> cache_lifecycle;

}  // namespace

std::optional<CachedTrack> upcoming_cache(bool following) {
    metadb_handle_ptr now;
    if (!play_control::get()->get_now_playing(now)) return {};
    const auto path = adjacent_track(now, following ? 2 : 1);
    if (!path) return {};
    const auto source = lookup(*path, true);
    if (!source) return {};
    auto probe = drive_client().open({source->path.fid, static_cast<std::uint64_t>(source->size),
        static_cast<std::uint64_t>(source->modified)});
    CachedTrack result{static_cast<std::uint64_t>(source->size)};
    for (const auto& [start, end] : audio_cache().resident_ranges(*source, probe->credential_generation())) {
        result.resident += end - start;
        if (start == 0) result.continuous = end;
    }
    return result;
}

}  // namespace foo_quark
