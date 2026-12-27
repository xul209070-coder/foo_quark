#include "audio_cache.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <list>
#include <mutex>
#include <unordered_map>

namespace foo_quark {
namespace {

struct BlockKey {
    std::string account, fid, generation;
    std::int64_t size, modified;
    std::uint64_t start;

    bool operator==(const BlockKey& other) const {
        return size == other.size && modified == other.modified && start == other.start &&
            account == other.account && fid == other.fid && generation == other.generation;
    }
};

struct BlockHash {
    std::size_t operator()(const BlockKey& key) const {
        auto hash = std::hash<std::string>{}(key.account);
        const auto combine = [&](std::size_t part) {
            hash ^= part + 0x9e3779b9u + (hash << 6) + (hash >> 2);
        };
        combine(std::hash<std::string>{}(key.fid));
        combine(std::hash<std::string>{}(key.generation));
        combine(std::hash<std::int64_t>{}(key.size));
        combine(std::hash<std::int64_t>{}(key.modified));
        combine(std::hash<std::uint64_t>{}(key.start));
        return hash;
    }
};

struct Block {
    BlockKey key;
    std::unique_ptr<std::byte[]> data;
    std::size_t charge;
    std::size_t first = 0, end = 0;
};

class ForegroundRead {
public:
    explicit ForegroundRead(std::atomic_uint& foreground, bool background)
        : counter_(background ? nullptr : &foreground) {
        if (counter_) ++*counter_;
    }
    ~ForegroundRead() {
        if (counter_) --*counter_;
    }
    ForegroundRead(const ForegroundRead&) = delete;
    ForegroundRead& operator=(const ForegroundRead&) = delete;
private:
    std::atomic_uint* counter_;
};

}  // namespace

struct AudioCache::Impl {
    mutable std::mutex mutex;
    std::atomic_uint foreground{0};
    std::size_t limit = 512 * mib;
    std::size_t used = 0;
    std::uint64_t revision = 0;
    bool stopped = false;
    std::list<Block> blocks;
    std::unordered_map<BlockKey, std::list<Block>::iterator, BlockHash> lookup;
    std::vector<library::Source> retained;

    void evict_until(std::size_t target) {
        while (used > target) {
            auto eligible = std::find_if(blocks.rbegin(), blocks.rend(), [&](const auto& block) {
                return std::none_of(retained.begin(), retained.end(), [&](const auto& source) {
                    return block.key.account == source.path.account && block.key.fid == source.path.fid &&
                        block.key.size == source.size && block.key.modified == source.modified;
                });
            });
            const auto victim = eligible == blocks.rend() ? std::prev(blocks.end()) : std::prev(eligible.base());
            used -= victim->charge;
            lookup.erase(victim->key);
            blocks.erase(victim);
        }
    }

    void clear_locked() {
        ++revision;
        decltype(lookup){}.swap(lookup);
        blocks.clear();
        used = 0;
    }

    std::size_t copy(const BlockKey& key, std::size_t start, void* buffer, std::size_t count) {
        const auto hit = lookup.find(key);
        if (hit == lookup.end()) return 0;
        const auto block = hit->second;
        if (start < block->first || start >= block->end) return 0;
        const auto copied = (std::min)(count, block->end - start);
        std::memcpy(buffer, block->data.get() + start, copied);
        blocks.splice(blocks.begin(), blocks, block);
        return copied;
    }

    void store(const BlockKey& key, std::size_t block_size, std::size_t start,
        const void* buffer, std::size_t count) {
        auto hit = lookup.find(key);
        if (hit == lookup.end()) {
            // Charge the buffer and the two copies of its key, links and hash buckets.
            constexpr std::size_t node_overhead = sizeof(Block) + sizeof(BlockKey) + 128;
            const auto charge = block_size + node_overhead +
                2 * (key.account.size() + key.fid.size() + key.generation.size() + 3);
            if (limit < charge) return;
            evict_until(limit - charge);
            blocks.push_front({key, std::make_unique_for_overwrite<std::byte[]>(block_size), charge});
            try {
                hit = lookup.emplace(key, blocks.begin()).first;
            } catch (...) {
                blocks.pop_front();
                throw;
            }
            used += charge;
        }
        auto block = hit->second;
        const auto end = start + count;
        std::memcpy(block->data.get() + start, buffer, count);
        if (start > block->end || end < block->first) {
            block->first = start;
            block->end = end;
        } else {
            block->first = (std::min)(block->first, start);
            block->end = (std::max)(block->end, end);
        }
        blocks.splice(blocks.begin(), blocks, block);
    }
};

AudioCache::AudioCache() : impl_(std::make_unique<Impl>()) {}
AudioCache::~AudioCache() = default;

std::size_t AudioCache::read_blocks(const library::Source& source, std::string_view generation,
    std::uint64_t offset, void* buffer, std::size_t bytes, const Fill& fill, const Check& check,
    bool background) {
    check();
    if (source.size <= 0 || offset > static_cast<std::uint64_t>(source.size) || (!buffer && bytes)) {
        throw std::invalid_argument("无效的音频读取范围。");
    }
    const auto size = static_cast<std::uint64_t>(source.size);
    const auto total = static_cast<std::size_t>((std::min)(size - offset, static_cast<std::uint64_t>(bytes)));
    if (total == 0) return 0;
    ForegroundRead foreground(impl_->foreground, background);
    auto* output = static_cast<std::byte*>(buffer);
    const BlockKey source_key{source.path.account, source.path.fid, std::string(generation),
        source.size, source.modified, 0};
    BlockKey key = source_key;
    std::size_t done = 0;
    while (done < total) {
        const auto position = offset + done;
        const auto within = static_cast<std::size_t>(position % block_bytes);
        key.start = position - within;
        const auto block_size = static_cast<std::size_t>((std::min)(size - key.start,
            static_cast<std::uint64_t>(block_bytes)));
        const auto count = (std::min)(total - done, block_size - within);
        std::size_t cached = 0;
        std::uint64_t revision;
        {
            const std::lock_guard lock(impl_->mutex);
            revision = impl_->revision;
            cached = impl_->copy(key, within, output + done, count);
        }
        if (cached < count) {
            const auto needed = count - cached;
            auto* destination = output + done + cached;
            const auto amount = fill(position + cached, destination, needed);
            check();
            if (amount != needed) throw std::runtime_error("夸克网盘读取未达到请求长度。");
            if (!generation.empty()) {
                const std::lock_guard lock(impl_->mutex);
                if (!impl_->stopped && impl_->revision == revision) {
                    try {
                        impl_->store(key, block_size, within + cached, destination, amount);
                    } catch (const std::bad_alloc&) {
                        // A cache allocation failure must not interrupt data already read.
                    }
                }
            }
        }
        done += count;
        check();
    }
    return done;
}

std::vector<AudioCache::ByteRange> AudioCache::resident_ranges(const library::Source& source,
    std::string_view generation) const {
    if (generation.empty()) return {};
    std::vector<ByteRange> ranges;
    {
        const std::lock_guard lock(impl_->mutex);
        for (const auto& block : impl_->blocks) {
            const auto& key = block.key;
            if (key.account == source.path.account && key.fid == source.path.fid && key.generation == generation &&
                key.size == source.size && key.modified == source.modified && block.first < block.end) {
                ranges.emplace_back(key.start + block.first, key.start + block.end);
            }
        }
    }
    std::sort(ranges.begin(), ranges.end());
    std::vector<ByteRange> merged;
    for (auto range : ranges) {
        if (!merged.empty() && range.first <= merged.back().second) {
            merged.back().second = (std::max)(merged.back().second, range.second);
        } else merged.push_back(range);
    }
    return merged;
}

std::size_t AudioCache::copy_resident(const library::Source& source, std::string_view generation,
    std::uint64_t offset, void* buffer, std::size_t bytes) {
    const auto within = static_cast<std::size_t>(offset % block_bytes);
    const std::lock_guard lock(impl_->mutex);
    return impl_->copy({source.path.account, source.path.fid, std::string(generation), source.size,
        source.modified, offset - within}, within, buffer, (std::min)(bytes, block_bytes - within));
}

void AudioCache::set_limit_mib(std::uint32_t limit) {
    const std::lock_guard lock(impl_->mutex);
    if (impl_->stopped) return;
    impl_->limit = static_cast<std::size_t>((std::min)(limit, 4096u)) * mib;
    if (impl_->limit == 0) impl_->clear_locked();
    else impl_->evict_until(impl_->limit);
}

std::size_t AudioCache::limit_bytes() const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->limit;
}

std::size_t AudioCache::charged_bytes() const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->used;
}

bool AudioCache::foreground_busy() const noexcept {
    return impl_->foreground.load() != 0;
}

void AudioCache::retain(std::vector<library::Source> sources) {
    const std::lock_guard lock(impl_->mutex);
    impl_->retained = std::move(sources);
}

void AudioCache::clear() {
    const std::lock_guard lock(impl_->mutex);
    impl_->clear_locked();
}

void AudioCache::stop() {
    const std::lock_guard lock(impl_->mutex);
    impl_->stopped = true;
    impl_->limit = 0;
    impl_->clear_locked();
}

AudioCache& audio_cache() {
    static AudioCache cache;
    return cache;
}

}  // namespace foo_quark
