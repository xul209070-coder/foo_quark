#include "metadata.h"
#include <cmath>
#include <cstring>
#include <string>

DECLARE_COMPONENT_VERSION("Quark cue probe", "0.0.1", "Isolated CUE and cover probe")
VALIDATE_COMPONENT_FILENAME("foo_quark_cue_probe.dll")

namespace foo_quark {
std::string media_uri(const library::Source& source) { return "qcuesmoke://local/" + source.path.name; }
}

namespace {
std::string profile_file(const char* filename) { return std::string(core_api::get_profile_path()) + "\\" + filename; }

class ProbeFS : public filesystem_v3 {
public:
    bool is_our_path(const char* path) override {
        return std::strcmp(path, "qcuesmoke://local/embedded.flac") == 0 ||
            std::strcmp(path, "qcuesmoke://local/external.flac") == 0 ||
            std::strcmp(path, "qcuesmoke://local/external.cue") == 0;
    }
    bool get_canonical_path(const char* path, pfc::string_base& out) override {
        if (!is_our_path(path)) return false;
        out = path;
        return true;
    }
    bool get_display_path(const char* path, pfc::string_base& out) override { return get_canonical_path(path, out); }
    bool relative_path_parse(const char* relative, const char* base, pfc::string_base& out) override {
        ++resolves;
        if (std::strcmp(base, "qcuesmoke://local/external.cue") != 0 || std::strcmp(relative, "external.flac") != 0) return false;
        out = "qcuesmoke://local/external.flac";
        return true;
    }
    void open(file_ptr& out, const char* path, t_open_mode mode, abort_callback& abort) override {
        if (!is_our_path(path)) throw exception_io_no_handler_for_path();
        if ((mode & open_mode_mask) != open_mode_read) throw exception_io_denied_readonly();
        g_open_read(out, profile_file(std::strrchr(path, '/') + 1).c_str(), abort);
    }
    t_filestats2 get_stats2(const char* path, std::uint32_t flags, abort_callback& abort) override {
        file_ptr f;
        open(f, path, open_mode_read, abort);
        auto st = f->get_stats2_(flags, abort);
        st.set_readonly(true);
        st.set_remote();
        return st;
    }
    bool is_remote(const char*) override { return false; }
    bool supports_content_types() override { return false; }
    char pathSeparator() override { return '/'; }
    void list_directory_v3(const char*, directory_callback_v3&, unsigned, abort_callback&) override { throw exception_io_not_directory(); }
    void remove(const char*, abort_callback&) override { throw exception_io_denied_readonly(); }
    void move(const char*, const char*, abort_callback&) override { throw exception_io_denied_readonly(); }
    void move_overwrite(const char*, const char*, abort_callback&) override { throw exception_io_denied_readonly(); }
    void create_directory(const char*, abort_callback&) override { throw exception_io_denied_readonly(); }
    void make_directory(const char*, abort_callback&, bool*) override { throw exception_io_denied_readonly(); }
    static inline unsigned resolves = 0;
};
static service_factory_single_t<ProbeFS> fs;

bool has_sound(const audio_chunk& chunk) {
    for (t_size i = 0; i < chunk.get_sample_count() * chunk.get_channels(); ++i) {
        if (std::abs(chunk.get_data()[i]) > 0.01) return true;
    }
    return false;
}

void inspect(const char* name, std::string& result) {
    auto& abort = fb2k::noAbort;
    const foo_quark::library::Source source{{"default", "fixture", name}, "0", 0, 0};
    const auto tags = foo_quark::metadata::scan(source, abort);
    result += std::string(name) + " scan count=" + std::to_string(tags.size()) + "\n";
    if (tags.size() != 2 || tags[0].index != 1 || tags[1].index != 2 ||
        tags[0].tags.title != "Silent First" || tags[1].tags.title != "Tone Second" ||
        tags[0].tags.artist != "Cue Fixture Artist" || tags[1].tags.album != "Cue Fixture Album") {
        throw std::runtime_error("unexpected CUE ids or title/artist/album");
    }
    input_decoder::ptr decoder;
    input_entry::g_open_for_decoding(decoder, {}, foo_quark::media_uri(source).c_str(), abort);
    audio_chunk_impl chunk;
    decoder->initialize(tags[0].index, 0, abort);
    if (!decoder->run(chunk, abort) || has_sound(chunk)) throw std::runtime_error("first subsong not silent");
    decoder->initialize(tags[1].index, 0, abort);
    if (!decoder->run(chunk, abort) || !has_sound(chunk) || chunk.get_srate() != 96000) throw std::runtime_error("second subsong not at expected offset");
    result += std::string("PASS native CUE tags/subsongs/offsets ") + name + "\n";
    if (std::strcmp(name, "embedded.flac") == 0) {
        const auto cover = foo_quark::metadata::front_cover(source, abort);
        if (cover.size() < 8 || cover[0] != 0x89 || cover[1] != 0x50 || cover[2] != 0x4e || cover[3] != 0x47) {
            throw std::runtime_error("embedded cover not found or invalid PNG");
        }
        result += "PASS native front cover PNG bytes=" + std::to_string(cover.size()) + "\n";
    }
}

void run() {
    if (!core_api::is_portable_mode_enabled()) return;
    std::string result;
    for (const auto name : {"embedded.flac", "external.cue"}) {
        try { inspect(name, result); }
        catch (const std::exception& error) { result += std::string("FAIL ") + name + " " + error.what() + "\n"; }
    }
    result += "relative_path_parse calls=" + std::to_string(ProbeFS::resolves) + "\n";
    file_ptr marker;
    auto& abort = fb2k::noAbort;
    filesystem::g_open_write_new(marker, profile_file("metadata-result.txt").c_str(), abort);
    marker->write(result.data(), result.size(), abort);
}
FB2K_RUN_ON_INIT(run);
}
