#include "audio_cache.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {

using foo_quark::AudioCache;
using foo_quark::library::Source;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::byte sample(std::uint64_t offset) {
    return static_cast<std::byte>((offset * 17 + offset / 13) % 251);
}

void test_reads() {
    constexpr auto block = AudioCache::block_bytes;
    AudioCache cache;
    expect(cache.limit_bytes() == 512 * AudioCache::mib, "Default cache is not 512 MiB");
    const Source source{{"account", "fid", "test.flac"}, "0", 6 * block + 13, 32};
    unsigned calls = 0;
    bool active = true;
    const auto fill = [&](std::uint64_t offset, void* out, std::size_t count) {
        expect(cache.foreground_busy(), "Demand I/O was not marked as foreground");
        ++calls;
        auto* bytes = static_cast<std::byte*>(out);
        for (std::size_t i = 0; i < count; ++i) bytes[i] = sample(offset + i);
        return count;
    };
    const auto check = [&] {
        if (!active) throw std::runtime_error("revoked");
    };
    std::vector<std::byte> out(block);
    const auto read = [&](const Source& track, std::string_view generation, std::uint64_t offset,
                          std::size_t count) {
        std::fill(out.begin(), out.end(), std::byte{0xff});
        const auto got = cache.read_blocks(track, generation, offset, out.data(), count, fill, check);
        for (std::size_t i = 0; i < got; ++i) expect(out[i] == sample(offset + i), "Incorrect cached byte");
        return got;
    };

    expect(read(source, "generation-1", block - 64, 128) == 128 && calls == 2,
        "A cross-block read did not fill both ranges");
    expect(read(source, "generation-1", block - 64, 128) == 128 && calls == 2,
        "A cross-block read missed resident bytes");
    expect(read(source, "generation-1", block, 128) == 128 && calls == 3,
        "A partially cached read did not fill the missing suffix");
    expect(read(source, "generation-1", block, 128) == 128 && calls == 3,
        "The earlier and later bytes were not merged");
    expect(cache.resident_ranges(source, "generation-1") ==
        std::vector<AudioCache::ByteRange>{{block - 64, block + 128}}, "Resident ranges did not merge across blocks");
    expect(cache.resident_ranges(source, "generation-2").empty(), "Resident ranges leaked across credentials");
    auto changed = source;
    changed.modified++;
    read(changed, "generation-1", block, 128);
    read(source, "generation-2", block, 128);
    changed = source;
    changed.path.account = "other";
    read(changed, "generation-1", block, 128);
    expect(calls == 6, "Cache reused an unrelated source version, account or generation");

    active = false;
    bool rejected = false;
    try { read(source, "generation-1", block, 128); } catch (const std::exception&) { rejected = true; }
    expect(rejected && calls == 6, "Credential expiry check was skipped on a cache hit");
    active = true;
    expect(read(source, "generation-1", static_cast<std::uint64_t>(source.size - 7), 16) == 7,
        "A read crossing EOF did not return the correct length");

    cache.clear();
    cache.set_limit_mib(1);
    for (std::size_t i = 0; i < 4; ++i) {
        read(source, "generation-1", i * block, block);
        expect(cache.charged_bytes() <= cache.limit_bytes(), "Cache exceeded its configured budget");
    }
    const auto after_fill = calls;
    read(source, "generation-1", 3 * block, block);
    expect(calls == after_fill, "Eviction lost the newest block");
    read(source, "generation-1", 0, block);
    expect(calls == after_fill + 1, "Eviction kept the oldest block beyond the limit");
    cache.set_limit_mib(0);
    expect(cache.charged_bytes() == 0, "Disabling the cache retained audio");
    expect(cache.resident_ranges(source, "generation-1").empty(), "Discarded audio still appeared resident");
    read(source, "generation-1", 0, block);
    expect(cache.charged_bytes() == 0, "Disabled cache charged an audio block");
}

void test_prefetch() {
    AudioCache cache;
    const Source source{{"account", "next", "next.flac"}, "0", 256, 1};
    std::byte out[256]{};
    unsigned calls = 0;
    const auto fill = [&](std::uint64_t offset, void* target, std::size_t count) {
        expect(!cache.foreground_busy(), "Prefetch was marked as foreground");
        ++calls;
        auto* bytes = static_cast<std::byte*>(target);
        for (std::size_t i = 0; i < count; ++i) bytes[i] = sample(offset + i);
        return count;
    };
    cache.read_blocks(source, "generation", 0, out, sizeof(out), fill, [] {}, true);
    cache.read_blocks(source, "generation", 0, out, sizeof(out),
        [](std::uint64_t, void*, std::size_t) -> std::size_t {
            throw std::runtime_error("Foreground did not reuse prefetch bytes");
        }, [] {});
    expect(calls == 1 && out[255] == sample(255), "Prefetch changed the audio payload");
    cache.clear();
    cache.read_blocks(source, "generation", 0, out, sizeof(out),
        [&](std::uint64_t offset, void* target, std::size_t count) {
            const auto completed = fill(offset, target, count);
            cache.clear();
            return completed;
        }, [] {}, true);
    expect(cache.charged_bytes() == 0, "A fill already in progress repopulated a cleared cache");
    cache.stop();
    cache.set_limit_mib(1);
    expect(cache.limit_bytes() == 0 && cache.charged_bytes() == 0, "Shutdown reopened the cache");
}

}  // namespace

int main() {
    try {
        test_reads();
        test_prefetch();
        std::cout << "foo_quark audio cache tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
