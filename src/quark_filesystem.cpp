#include "component.h"
#include "audio_cache.h"
#include "cue_text.h"
#include "vfs_diagnostics.h"

#include <cstring>
#include <limits>

namespace foo_quark {
namespace {

t_filetimestamp timestamp(std::int64_t milliseconds) {
    constexpr t_filetimestamp epoch = 116444736000000000ULL;
    constexpr t_filetimestamp ticks_per_millisecond = 10000;
    if (milliseconds <= 0 || static_cast<t_filetimestamp>(milliseconds) >
            ((std::numeric_limits<t_filetimestamp>::max)() - epoch) / ticks_per_millisecond) {
        return filetimestamp_invalid;
    }
    return epoch + static_cast<t_filetimestamp>(milliseconds) * ticks_per_millisecond;
}

t_filestats2 stats_for(const library::Source& source) {
    t_filestats2 stats;
    stats.m_size = static_cast<t_filesize>(source.size);
    stats.m_timestamp = timestamp(source.modified);
    stats.set_file(true);
    stats.set_readonly(true);
    stats.set_remote(false);
    stats.set_attrib(t_filestats2::attr_network, true);
    return stats;
}

library::Source lookup(const library::TrackPath& path) {
    const auto track = music_library().find_track(path.account, path.fid);
    if (cue::is_media_alias(path.name)) {
        const auto source = music_library().cue_source(path.account, path.fid, path.name);
        if (!source) throw exception_io_not_found("找不到此 CUE 分轨关联的夸克原文件。");
        return *source;
    }
    if (!track) throw exception_io_not_found("曲目未加入此播放器配置的夸克音乐库。");
    if (cue::is_cue_filename(path.name) != cue::is_cue_filename(track->source.path.name)) {
        throw exception_io_no_handler_for_path();
    }
    return track->source;
}

library::TrackPath require_path(const char* path) {
    auto parsed = library::parse_track_uri(path);
    if (!parsed) throw exception_io_no_handler_for_path();
    return *parsed;
}

[[noreturn]] void throw_sdk_error(const quark::Error& error) {
    using Kind = quark::ErrorKind;
    switch (error.kind()) {
    case Kind::cancelled: throw exception_aborted();
    case Kind::missing: throw exception_io_not_found(error.what());
    case Kind::login:
    case Kind::credential: throw exception_io_net_credentials(error.what());
    case Kind::denied: throw exception_io_denied(error.what());
    case Kind::host: throw exception_io_net_security(error.what());
    case Kind::network:
    case Kind::rate: throw exception_io_net(error.what());
    default: throw exception_io(error.what());
    }
}

class CloudFile : public file_v2 {
public:
    CloudFile(library::Source source, std::unique_ptr<quark::Reader> reader)
        : stats_(stats_for(source)), source_(std::move(source)), reader_(std::move(reader)),
          diagnostics_(vfs_diagnostics_enabled()) {}

    t_size read(void* buffer, t_size bytes, abort_callback& abort) override {
        abort.check();
        std::size_t fetched = 0;
        try {
            auto& cache = audio_cache();
            const auto cancel = [&abort] { return abort.is_aborting(); };
            const bool background = MetadataReadScope::active();
            const auto count = cache.read_blocks(source_, reader_->credential_generation(), position_, buffer, bytes,
                [&](auto offset, auto output, auto size) {
                    if (background) {
                        while (cache.foreground_busy()) abort.sleep(0.025);
                    }
                    const auto amount = reader_->read_at(offset, output, size, cancel);
                    fetched += amount;
                    return amount;
                }, [&] { reader_->check_active(cancel); }, background);
            if (diagnostics_) vfs_diagnostic("read", position_, bytes, count, fetched);
            position_ += count;
            return count;
        } catch (const quark::Error& error) {
            if (diagnostics_) vfs_diagnostic("read", position_, bytes, 0, fetched, static_cast<int>(error.kind()));
            throw_sdk_error(error);
        }
    }

    void seek(t_filesize position, abort_callback& abort) override {
        abort.check();
        if (position > stats_.m_size) {
            if (diagnostics_) vfs_diagnostic("seek-past-eof", position_, position, 0, 0, 100);
            throw exception_io_seek_out_of_range();
        }
        if (diagnostics_) vfs_diagnostic("seek", position_, position, 0, 0);
        if (position != position_) reader_->reset();
        position_ = position;
    }

    t_filesize get_position(abort_callback& abort) override { abort.check(); return position_; }
    t_filestats2 get_stats2(std::uint32_t, abort_callback& abort) override { abort.check(); return stats_; }
    void reopen(abort_callback& abort) override { seek(0, abort); }
    bool can_seek() override { return true; }
    bool get_content_type(pfc::string_base&) override { return false; }
    void write(const void*, t_size, abort_callback&) override { throw exception_io_denied_readonly(); }
    void resize(t_filesize, abort_callback&) override { throw exception_io_denied_readonly(); }

private:
    t_filestats2 stats_;
    library::Source source_;
    std::unique_ptr<quark::Reader> reader_;
    bool diagnostics_;
    t_filesize position_ = 0;
};

class CueFile : public file_v2 {
public:
    CueFile(const library::Source& source, std::string text)
        : stats_(stats_for(source)), text_(std::move(text)) { stats_.m_size = text_.size(); }

    t_size read(void* buffer, t_size bytes, abort_callback& abort) override {
        abort.check();
        bytes = (std::min)(bytes, text_.size() - position_);
        if (bytes) std::memcpy(buffer, text_.data() + position_, bytes);
        position_ += bytes;
        return bytes;
    }
    void seek(t_filesize position, abort_callback& abort) override {
        abort.check();
        if (position > text_.size()) throw exception_io_seek_out_of_range();
        position_ = static_cast<t_size>(position);
    }
    t_filesize get_position(abort_callback& abort) override { abort.check(); return position_; }
    t_filestats2 get_stats2(std::uint32_t, abort_callback& abort) override { abort.check(); return stats_; }
    void reopen(abort_callback& abort) override { seek(0, abort); }
    bool can_seek() override { return true; }
    bool is_in_memory() override { return true; }
    bool get_content_type(pfc::string_base&) override { return false; }
    void write(const void*, t_size, abort_callback&) override { throw exception_io_denied_readonly(); }
    void resize(t_filesize, abort_callback&) override { throw exception_io_denied_readonly(); }

private:
    t_filestats2 stats_;
    std::string text_;
    t_size position_ = 0;
};

class CloudFilesystem : public filesystem_v3 {
public:
    bool is_our_path(const char* path) override {
        return library::parse_track_uri(path).has_value();
    }

    bool get_canonical_path(const char* path, pfc::string_base& out) override {
        const auto parsed = library::parse_track_uri(path);
        if (!parsed) return false;
        const auto canonical = cue::is_media_alias(parsed->name) ? library::make_track_uri(*parsed)
            : media_uri({*parsed, "0", 0, 0});
        out = canonical.c_str();
        return true;
    }

    bool get_display_path(const char* path, pfc::string_base& out) override {
        const auto parsed = library::parse_track_uri(path);
        if (!parsed) return false;
        out = path;
        return true;
    }

    bool relative_path_parse(const char* relative, const char* base, pfc::string_base& out) override {
        const auto cue_path = library::parse_track_uri(base);
        if (!cue_path || !cue::is_cue_filename(cue_path->name) || !cue::is_media_alias(relative)) return false;
        try {
            const auto source = music_library().cue_source(cue_path->account, cue_path->fid, relative);
            if (!source) return false;
            out = media_uri(*source).c_str();
            return true;
        } catch (const std::exception&) {
            return false;
        }
    }

    void open(file_ptr& out, const char* path, t_open_mode mode, abort_callback& abort) override {
        abort.check();
        const auto parsed = require_path(path);
        if ((mode & open_mode_mask) != open_mode_read) throw exception_io_denied_readonly();
        try {
            auto source = lookup(parsed);
            if (cue::is_cue_filename(source.path.name)) {
                auto text = music_library().cue_text(source.path.account, source.path.fid);
                if (!text) throw exception_io_not_found("请从夸克目录重新导入此 CUE 文件。");
                out = fb2k::service_new<CueFile>(source, std::move(*text));
                return;
            }
            auto& client = drive_client();
            if (parsed.account != client.account_id()) {
                throw exception_io_net_credentials("此曲目属于另一个夸克凭证槽。");
            }
            auto reader = client.open({source.path.fid, static_cast<std::uint64_t>(source.size),
                static_cast<std::uint64_t>(source.modified)});
            out = fb2k::service_new<CloudFile>(std::move(source), std::move(reader));
        } catch (const quark::Error& error) {
            throw_sdk_error(error);
        }
    }

    t_filestats2 get_stats2(const char* path, std::uint32_t, abort_callback& abort) override {
        abort.check();
        const auto source = lookup(require_path(path));
        auto stats = stats_for(source);
        if (cue::is_cue_filename(source.path.name)) {
            const auto text = music_library().cue_text(source.path.account, source.path.fid);
            if (!text) throw exception_io_not_found("请从夸克目录重新导入此 CUE 文件。");
            stats.m_size = text->size();
        }
        return stats;
    }

    // The host's CUE wrapper requires local-style semantics for finite, seekable files.
    bool is_remote(const char*) override { return false; }
    bool supports_content_types() override { return false; }
    char pathSeparator() override { return '/'; }
    void list_directory_v3(const char*, directory_callback_v3&, unsigned, abort_callback&) override {
        throw exception_io_not_directory();
    }
    void remove(const char*, abort_callback&) override { throw exception_io_denied_readonly(); }
    void move(const char*, const char*, abort_callback&) override { throw exception_io_denied_readonly(); }
    void move_overwrite(const char*, const char*, abort_callback&) override { throw exception_io_denied_readonly(); }
    void create_directory(const char*, abort_callback&) override { throw exception_io_denied_readonly(); }
    void make_directory(const char*, abort_callback&, bool*) override { throw exception_io_denied_readonly(); }
};

static service_factory_single_t<CloudFilesystem> cloud_filesystem;

}  // namespace
}  // namespace foo_quark
