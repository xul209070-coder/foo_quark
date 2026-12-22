#include "audio_cache.h"
#include "component.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace foo_quark {
namespace {

using namespace std::chrono_literals;

struct TracksToPrefetch {
    library::TrackPath current;
    std::optional<library::TrackPath> next;
};

std::optional<library::Source> lookup(const library::TrackPath& path) {
    if (path.account != drive_client().account_id()) return std::nullopt;
    auto track = music_library().find_track(path.account, path.fid);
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
    const auto current = lookup(tracks.current);
    const auto next = tracks.next ? lookup(*tracks.next) : std::nullopt;
    // Leave room for index overhead and unscheduled reads near the playback position.
    const auto budget = static_cast<std::uint64_t>(limit - limit / 16);
    constexpr std::uint64_t next_head = 2 * AudioCache::mib;
    const auto next_size = next ? static_cast<std::uint64_t>(next->size) : 0;
    const auto prefix = (std::min)({next_size, next_head, budget / 4});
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

std::optional<library::TrackPath> adjacent_track(const metadb_handle_ptr& item) {
    const auto order = playlist_manager::get();
    if (order->playback_order_get_active() != 0 || order->queue_is_active() ||
        play_control::get()->get_stop_after_current()) return std::nullopt;
    t_size playlist = 0, index = 0;
    if (!order->get_playing_item_location(&playlist, &index)) return std::nullopt;
    const auto count = order->playlist_get_item_count(playlist);
    if (index >= count || count - index < 2) return std::nullopt;
    metadb_handle_ptr playing, next;
    if (!order->playlist_get_item_handle(playing, playlist, index) || playing != item ||
        !order->playlist_get_item_handle(next, playlist, index + 1)) return std::nullopt;
    return library::parse_track_uri(next->get_path());
}

class TrackPrefetch : public play_callback_static {
public:
    unsigned get_flags() override {
        return flag_on_playback_new_track | flag_on_playback_stop | flag_on_playback_starting;
    }

    void on_playback_starting(play_control::t_track_command, bool) noexcept override { cancel(); }
    void on_playback_stop(play_control::t_stop_reason) noexcept override { cancel(); }
    void on_playback_new_track(metadb_handle_ptr item) noexcept override {
        try {
            queue()->cancel();
            auto current = library::parse_track_uri(item->get_path());
            if (!current || audio_cache().limit_bytes() == 0) return;
            fb2k::inMainThread([item = std::move(item), current = std::move(*current)]() mutable {
                try {
                    metadb_handle_ptr now;
                    if (!play_control::get()->get_now_playing(now) || now != item) return;
                    auto next = adjacent_track(item);
                    if (next && next->account == current.account && next->fid == current.fid) next.reset();
                    queue()->submit({std::move(current), std::move(next)});
                } catch (...) {
                    // A track may vanish between a callback and the queued check.
                }
            });
        } catch (...) {
            // Playback callbacks cannot propagate errors.
        }
    }
    void on_playback_seek(double) noexcept override {}
    void on_playback_pause(bool) noexcept override {}
    void on_playback_edited(metadb_handle_ptr) noexcept override {}
    void on_playback_dynamic_info(const file_info&) noexcept override {}
    void on_playback_dynamic_info_track(const file_info&) noexcept override {}
    void on_playback_time(double) noexcept override {}
    void on_volume_change(float) noexcept override {}

private:
    static void cancel() noexcept {
        try { queue()->cancel(); } catch (...) {}
    }
};

class CacheLifecycle : public initquit {
public:
    void on_init() override {
        try {
            audio_cache().set_limit_mib(music_library().state().cache_mib);
        } catch (const std::exception&) {
            console::print("foo_quark: 未能读取音频缓存设置。");
        }
    }
    void on_quit() override {
        queue()->stop();
        audio_cache().stop();
    }
};

static play_callback_static_factory_t<TrackPrefetch> track_prefetch;
static initquit_factory_t<CacheLifecycle> cache_lifecycle;

}  // namespace
}  // namespace foo_quark
