#include "component.h"
#include "cue_text.h"
#include "music_download.h"

#include <chrono>
#include <atomic>
#include <fstream>
#include <nlohmann/json.hpp>

namespace foo_quark {
namespace {

using Clock = std::chrono::steady_clock;
using nlohmann::json;

std::atomic<std::int64_t> started{0}, last_start_ms{-1}, last_switch_ms{-1};
std::atomic_bool is_switch{false};

std::int64_t monotonic_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

std::optional<CachedTrack> current_cache() {
    metadb_handle_ptr now;
    if (!play_control::get()->get_now_playing(now)) return {};
    const auto path = library::parse_track_uri(now->get_path());
    if (!path || path->account != drive_client().account_id()) return {};
    const auto track = music_library().find_track(path->account, path->fid);
    if (!track) return {};
    auto source = track->source;
    if (cue::is_cue_filename(source.path.name)) {
        const auto targets = music_library().cue_dependencies(source);
        if (targets.size() != 1) return {};
        source = targets.front();
    }
    CachedTrack result{static_cast<std::uint64_t>(source.size)};
    const auto probe = drive_client().open({source.path.fid, result.size, static_cast<std::uint64_t>(source.modified)});
    const auto position = music_download().read_position(source);
    for (const auto& [start, end] : audio_cache().resident_ranges(source, probe->credential_generation())) {
        result.resident += end - start;
        if (start <= position && position < end) result.continuous = end - position;
    }
    return result;
}

void append_track(json& out, const char* key, const std::optional<CachedTrack>& track) {
    if (track) out[key] = {{"size", track->size}, {"resident", track->resident}, {"continuous", track->continuous}};
}

class Diagnostics {
public:
    void start() {
        directory_ = data_directory();
        timer_ = SetTimer(nullptr, 0, 1000, tick);
    }
    void stop() { if (timer_) KillTimer(nullptr, std::exchange(timer_, 0)); }

    void update() {
        if (!std::filesystem::is_regular_file(directory_ / L"network-diagnostics.enabled")) {
            previous_ = {};
            return;
        }
        const auto now = Clock::now();
        const auto network = drive_client().transfer_stats();
        const auto engine = music_download().stats();
        const auto seconds = std::chrono::duration<double>(now - previous_).count();
        const auto speed = [&](std::uint64_t bytes, std::uint64_t old) {
            return previous_ == Clock::time_point{} || seconds <= 0 ? 0.0 : (bytes - old) / seconds;
        };
        json report{{"unix_ms", std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count()},
            {"mode", network_mode_name(music_download().mode())},
            {"upstream_Bps", speed(network.bytes, previous_network_.bytes)},
            {"decoder_Bps", speed(engine.delivered, previous_engine_.delivered)},
            {"upstream_bytes", network.bytes}, {"decoder_bytes", engine.delivered},
            {"cache_hit_bytes", engine.cached}, {"cache_bytes", audio_cache().charged_bytes()},
            {"parallel_active_jobs", engine.active}, {"parallel_limit", engine.parallelism},
            {"http_range_requests", network.requests}, {"ranges_le_512KiB", network.small_ranges},
            {"ranges_le_2MiB", network.medium_ranges}, {"ranges_over_2MiB", network.large_ranges},
            {"http1_responses", network.http1}, {"http2_responses", network.http2},
            {"reused_winhttp_host_handles", network.handle_reuse},
            {"head_waits", engine.head_waits}, {"head_wait_ms", engine.head_wait_ms},
            {"last_host_start_to_track_ms", last_start_ms.load()},
            {"last_host_switch_to_track_ms", last_switch_ms.load()},
            {"head_rescues", engine.rescues}, {"head_rescues_delivered", engine.recovered}};
        previous_ = now;
        previous_network_ = network;
        previous_engine_ = engine;
        append_track(report, "current_file", current_cache());
        append_track(report, "next_file", upcoming_cache());
        append_track(report, "following_file", upcoming_cache(true));
        const auto file = directory_ / L"network-performance.jsonl";
        std::error_code error;
        const auto size = std::filesystem::file_size(file, error);
        if (!error && size >= 8 * AudioCache::mib) {
            const auto old = directory_ / L"network-performance.previous.jsonl";
            if (!MoveFileExW(file.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) return;
        }
        std::ofstream stream(file, std::ios::app | std::ios::binary);
        stream << report.dump() << '\n';
    }

private:
    static void CALLBACK tick(HWND, UINT, UINT_PTR, DWORD) noexcept;
    UINT_PTR timer_{};
    std::filesystem::path directory_;
    Clock::time_point previous_{};
    quark::TransferStats previous_network_{};
    NetworkStats previous_engine_{};
};

Diagnostics diagnostics;
void CALLBACK Diagnostics::tick(HWND, UINT, UINT_PTR id, DWORD) noexcept {
    if (id != diagnostics.timer_) return;
    try { diagnostics.update(); } catch (const std::exception&) {}
}

} // namespace

void start_music_diagnostics() { diagnostics.start(); }
void stop_music_diagnostics() { diagnostics.stop(); }

void note_network_starting(bool switching) noexcept {
    is_switch = switching;
    started = monotonic_ms();
}

void note_network_track(bool cloud) noexcept {
    const auto begin = started.exchange(0);
    if (!cloud || !begin) return;
    auto& target = is_switch.load() ? last_switch_ms : last_start_ms;
    target = monotonic_ms() - begin;
}

} // namespace foo_quark
