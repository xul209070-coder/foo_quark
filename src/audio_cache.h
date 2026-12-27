#pragma once

#include "library/library.h"
#include "quark/client.h"

namespace foo_quark {

class AudioCache {
public:
    static constexpr std::size_t block_bytes = 256 * 1024;
    static constexpr std::size_t mib = 1024 * 1024;

    using Fill = std::function<std::size_t(std::uint64_t, void*, std::size_t)>;
    using Check = std::function<void()>;
    using ByteRange = std::pair<std::uint64_t, std::uint64_t>;

    AudioCache();
    ~AudioCache();
    AudioCache(const AudioCache&) = delete;
    AudioCache& operator=(const AudioCache&) = delete;

    std::size_t read(const library::Source& source, quark::Reader& reader, std::uint64_t offset,
        void* buffer, std::size_t bytes, const quark::Cancel& cancel = {}) {
        return read_blocks(source, reader.credential_generation(), offset, buffer, bytes,
            [&](auto at, auto out, auto size) { return reader.read_at(at, out, size, cancel); },
            [&] { reader.check_active(cancel); });
    }
    std::size_t prefetch(const library::Source& source, quark::Reader& reader, std::uint64_t offset,
        void* buffer, std::size_t bytes, const quark::Cancel& cancel) {
        return read_blocks(source, reader.credential_generation(), offset, buffer, bytes,
            [&](auto at, auto out, auto size) { return reader.read_at(at, out, size, cancel); },
            [&] { reader.check_active(cancel); }, true);
    }

    std::size_t read_blocks(const library::Source& source, std::string_view generation,
        std::uint64_t offset, void* buffer, std::size_t bytes, const Fill& fill, const Check& check,
        bool background = false);
    std::size_t copy_resident(const library::Source& source, std::string_view generation,
        std::uint64_t offset, void* buffer, std::size_t bytes);
    void set_limit_mib(std::uint32_t limit);
    std::size_t limit_bytes() const;
    std::size_t charged_bytes() const;
    bool foreground_busy() const noexcept;
    void retain(std::vector<library::Source> sources);
    std::vector<ByteRange> resident_ranges(const library::Source& source, std::string_view generation) const;
    void clear();
    void stop();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

AudioCache& audio_cache();

class BulkMetadataReadScope {
public:
    BulkMetadataReadScope() { ++depth_; }
    ~BulkMetadataReadScope() { --depth_; }
    BulkMetadataReadScope(const BulkMetadataReadScope&) = delete;
    BulkMetadataReadScope& operator=(const BulkMetadataReadScope&) = delete;
    static bool active() { return depth_ != 0; }
private:
    static inline thread_local unsigned depth_ = 0;
};

// Metadata readers use the same source cache but yield between Range requests.
class MetadataReadScope {
public:
    MetadataReadScope() { ++depth_; }
    ~MetadataReadScope() { --depth_; }
    MetadataReadScope(const MetadataReadScope&) = delete;
    MetadataReadScope& operator=(const MetadataReadScope&) = delete;
    static bool active() { return depth_ != 0; }
private:
    static inline thread_local unsigned depth_ = 0;
};

}  // namespace foo_quark
