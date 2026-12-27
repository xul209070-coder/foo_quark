#pragma once

#include "audio_cache.h"

namespace foo_quark {

enum class NetworkMode : unsigned { original, balanced, high };

struct NetworkStats {
    std::uint64_t delivered{}, cached{}, head_waits{}, head_wait_ms{}, rescues{}, recovered{};
    unsigned active{}, parallelism{};
};

class MusicDownload {
public:
    MusicDownload(quark::Client& client, AudioCache& cache);
    ~MusicDownload();
    void set_mode(NetworkMode mode);
    NetworkMode mode() const;
    void stop();
    void cancel_rolling();
    std::size_t demand(const library::Source& source, quark::Reader& fallback, std::uint64_t offset,
        void* output, std::size_t bytes, const quark::Cancel& cancel);
    bool warm(const library::Source& source, std::uint64_t start, std::uint64_t end,
        const quark::Cancel& cancel);
    NetworkStats stats() const;
    void record_read(const library::Source& source, std::uint64_t position, std::size_t delivered, std::size_t misses);
    std::uint64_t read_position(const library::Source& source) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

MusicDownload& music_download();
const char* network_mode_name(NetworkMode mode);
void configure_music_download(NetworkMode mode);
void start_music_diagnostics();
void stop_music_diagnostics();
void note_network_starting(bool switching) noexcept;
void note_network_track(bool cloud) noexcept;

struct CachedTrack {
    std::uint64_t size{}, resident{}, continuous{};
};
std::optional<CachedTrack> upcoming_cache(bool following = false);

} // namespace foo_quark
