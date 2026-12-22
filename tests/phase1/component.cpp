#include <foobar2000/SDK/foobar2000.h>

#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>

DECLARE_COMPONENT_VERSION("foo_quark SDK smoke", "0.0.1", "foobar2000 native SDK load test");
VALIDATE_COMPONENT_FILENAME("foo_quark_sdk_smoke.dll");

namespace {

constexpr auto probe_uri = "qsmoke://local/probe.flac";

std::string profile_file(const char* filename) {
    return std::string(core_api::get_profile_path()) + "\\" + filename;
}

class SmokeFilesystem : public filesystem_v3 {
public:
    bool is_our_path(const char* path) override { return std::strcmp(path, probe_uri) == 0; }
    bool get_canonical_path(const char* path, pfc::string_base& out) override {
        if (!is_our_path(path)) return false;
        out = probe_uri;
        return true;
    }
    bool get_display_path(const char* path, pfc::string_base& out) override {
        return get_canonical_path(path, out);
    }
    void open(file_ptr& out, const char* path, t_open_mode mode, abort_callback& abort) override {
        if (!is_our_path(path)) throw exception_io_no_handler_for_path();
        if ((mode & open_mode_mask) != open_mode_read) throw exception_io_denied_readonly();
        g_open_read(out, profile_file("probe.flac").c_str(), abort);
        ++opened;
    }
    t_filestats2 get_stats2(const char* path, std::uint32_t flags, abort_callback& abort) override {
        file_ptr f;
        open(f, path, open_mode_read, abort);
        return f->get_stats2_(flags, abort);
    }
    bool is_remote(const char*) override { return true; }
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

    static inline unsigned opened = 0;
};

static service_factory_single_t<SmokeFilesystem> smoke_filesystem;

bool contains_tone(const audio_chunk& chunk) {
    const auto* data = chunk.get_data();
    for (t_size i = 0; i < chunk.get_sample_count() * chunk.get_channels(); ++i) {
        if (std::abs(data[i]) > 0.01) return true;
    }
    return false;
}

void run_probe() {
    auto& abort = fb2k::noAbort;
    input_decoder::ptr decoder;
    input_entry::g_open_for_decoding(decoder, {}, probe_uri, abort);
    if (!SmokeFilesystem::opened || !decoder->can_seek()) {
        throw std::runtime_error("custom filesystem did not open a seekable native FLAC stream");
    }

    file_info_impl info;
    const auto subsong = decoder->get_subsong(0);
    decoder->get_info(subsong, info, abort);
    if (info.info_get_int("samplerate") != 96000 || info.info_get_int("bitspersample") != 24 ||
        std::strcmp(info.meta_get("title", 0) ? info.meta_get("title", 0) : "", "PhaseOneFixture") != 0) {
        throw std::runtime_error("unexpected FLAC technical parameters or title");
    }

    audio_chunk_impl chunk;
    decoder->initialize(subsong, 0, abort);
    if (!decoder->run(chunk, abort) || contains_tone(chunk)) {
        throw std::runtime_error("initial FLAC frame was not silent");
    }
    decoder->seek(3.0, abort);
    if (!decoder->run(chunk, abort) || chunk.get_srate() != 96000 || !contains_tone(chunk)) {
        throw std::runtime_error("FLAC seek did not decode the expected tone");
    }
}

class SmokeInit : public initquit {
public:
    void on_init() override {
        if (!core_api::is_portable_mode_enabled()) return;
        std::string result;
        try {
            run_probe();
            result = "PASS portable host, custom filesystem, FLAC 96 kHz / 24-bit, tag and 3 s seek\n";
        } catch (const std::exception& error) {
            result = std::string("FAIL ") + error.what() + "\n";
        }
        console::print(result.c_str());
        file_ptr marker;
        auto& abort = fb2k::noAbort;
        filesystem::g_open_write_new(marker, profile_file("phase1-result.txt").c_str(), abort);
        marker->write(result.data(), result.size(), abort);
    }
};

static initquit_factory_t<SmokeInit> smoke_init;

}  // namespace
