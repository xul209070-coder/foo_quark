#include "music_download.h"
#include "quark/http.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <thread>
#include <vector>

namespace quark::detail {
std::unique_ptr<Transport> make_loopback_winhttp(std::uint16_t port);
struct ClientTestAccess {
    static auto make(const std::filesystem::path& path, std::uint16_t port) {
        return std::unique_ptr<Client>(new Client(path, make_loopback_winhttp(port)));
    }
};
}

namespace {
using Clock = std::chrono::steady_clock;
using foo_quark::AudioCache;
using foo_quark::NetworkMode;

void exact(const std::vector<unsigned char>& buffer, std::uint64_t offset) {
    for (auto value : buffer) {
        if (value != static_cast<unsigned char>((offset * 7 + offset / 65521) % 251))
            throw std::runtime_error("Unexpected source bytes");
        ++offset;
    }
}

bool full(AudioCache& cache, const foo_quark::library::Source& source, std::string_view generation) {
    const auto ranges = cache.resident_ranges(source, generation);
    return ranges.size() == 1 && ranges[0] == AudioCache::ByteRange{0, static_cast<std::uint64_t>(source.size)};
}
}

int main(int argc, const char** argv) {
    if (argc != 6) return 2;
    try {
        const auto mode = static_cast<NetworkMode>(std::stoi(argv[3]));
        const auto size = std::stoll(argv[4]);
        const bool rolling = std::string_view(argv[5]) == "rolling";
        auto client = quark::detail::ClientTestAccess::make(std::filesystem::u8path(argv[2]),
            static_cast<std::uint16_t>(std::stoi(argv[1])));
        client->set_cookie("synthetic=loopback");
        const foo_quark::library::Source first{{"default", "current", "fixture.flac"}, "0", size, 1};
        const foo_quark::library::Source next{{"default", "next", "fixture.mp3"}, "0", size, 1};
        AudioCache cache;
        const auto both_mib = static_cast<std::uint32_t>((2 * size + AudioCache::mib - 1) / AudioCache::mib);
        cache.set_limit_mib(rolling ? 32 : (std::max)(32u, both_mib + 4));
        foo_quark::MusicDownload engine(*client, cache);
        engine.set_mode(mode);
        auto reader = client->open({"current", static_cast<std::uint64_t>(size), 1});
        const auto began = Clock::now();
        auto elapsed = [&] { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count(); };
        const auto foreground = [&](std::uint64_t offset, std::size_t count) {
            std::vector<unsigned char> output(count);
            const auto result = cache.read_blocks(first, reader->credential_generation(), offset, output.data(), count,
                [&](auto at, auto out, auto length) { return engine.demand(first, *reader, at, out, length, {}); },
                [&] { reader->check_active(); });
            if (result != count) throw std::runtime_error("Short foreground read");
            exact(output, offset);
        };
        if (std::string_view(argv[5]) == "no-validator") {
            foreground(0, 32768);
            if (engine.warm(first, 0, static_cast<std::uint64_t>(size), {}))
                throw std::runtime_error("Unvalidated source was accepted for parallel reads");
            std::cout << "{\"validatorless_fallback\":true}\n";
            return 0;
        }
        if (std::string_view(argv[5]) == "switch") {
            auto read = std::async(std::launch::async, [&] { foreground(0, 32768); });
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            engine.set_mode(NetworkMode::original);
            read.get();
            std::cout << "{\"live_original_fallback\":true}\n";
            return 0;
        }
        if (std::string_view(argv[5]) == "changed") {
            foreground(0, 32768);
            try {
                engine.warm(first, 512 * 1024, static_cast<std::uint64_t>(size), {});
            } catch (const quark::Error& e) {
                if (e.kind() != quark::ErrorKind::changed || !cache.resident_ranges(first, reader->credential_generation()).empty()) throw;
                std::cout << "{\"changed_source_rejected\":true}\n";
                return 0;
            }
            throw std::runtime_error("Mismatched strong validators were accepted");
        }
        const auto warm = [&](const auto& source, std::uint64_t limit) {
            if (mode != NetworkMode::original) {
                engine.warm(source, 0, limit, {});
                return;
            }
            auto sequential = client->open({source.path.fid, static_cast<std::uint64_t>(source.size), 1});
            std::vector<unsigned char> output(AudioCache::block_bytes);
            for (std::uint64_t offset = 0; offset < limit;) {
                offset += cache.prefetch(source, *sequential, offset, output.data(), output.size(), {});
            }
        };

        auto batch = std::async(std::launch::async, [&] {
            warm(first, rolling ? 24 * AudioCache::mib : static_cast<std::uint64_t>(size));
        });
        // Let the background schedule register the head before the decoder asks for it.
        std::this_thread::sleep_for(std::chrono::milliseconds(45));
        foreground(0, 32 * 1024);
        const auto start_ms = elapsed();
        batch.get();
        const auto full_ms = elapsed();
        if (rolling) {
            constexpr std::size_t read_size = 256 * 1024;
            for (std::uint64_t offset = 24 * AudioCache::mib; offset + read_size <= static_cast<std::uint64_t>(size); offset += read_size)
                foreground(offset, read_size);
            const auto before = client->transfer_stats().requests;
            foreground(size - read_size, read_size);
            if (before != client->transfer_stats().requests || cache.charged_bytes() > cache.limit_bytes() ||
                full(cache, first, reader->credential_generation())) throw std::runtime_error("Rolling cache invariant failed");
            std::cout << "{\"start_ms\":" << start_ms << ",\"rolling_ms\":" << elapsed()
                << ",\"cache_bytes\":" << cache.charged_bytes() << "}\n";
            return 0;
        }
        if (!full(cache, first, reader->credential_generation())) throw std::runtime_error("Current file is not fully cached");
        const auto before = client->transfer_stats();
        const auto seek_began = Clock::now();
        for (auto pos : {0ull, static_cast<unsigned long long>(size / 2), static_cast<unsigned long long>(size - 32768)}) {
            foreground(pos, 32768);
        }
        if (before.requests != client->transfer_stats().requests) throw std::runtime_error("Cached seek requested the network");
        const auto seek_us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - seek_began).count();
        warm(next, static_cast<std::uint64_t>(size));
        const auto ready_ms = elapsed();
        if (!full(cache, next, reader->credential_generation())) throw std::runtime_error("Next file is not fully cached");
        const auto stats = client->transfer_stats();
        const auto tasks = engine.stats();
        if (cache.charged_bytes() > cache.limit_bytes()) throw std::runtime_error("LRU budget exceeded");
        std::cout << "{\"start_ms\":" << start_ms << ",\"current_ms\":" << full_ms
            << ",\"next_ms\":" << ready_ms << ",\"three_cached_seeks_us\":" << seek_us
            << ",\"bytes\":" << stats.bytes << ",\"http_requests\":" << stats.requests
            << ",\"head_rescues\":" << tasks.rescues << ",\"recovered\":" << tasks.recovered
            << ",\"cache_bytes\":" << cache.charged_bytes() << "}\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
