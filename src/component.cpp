#include "component.h"

DECLARE_COMPONENT_VERSION("夸克网盘音乐 / Quark Drive", "0.4.6-beta", "foo_quark — 夸克音乐工作区与音乐资料库")
VALIDATE_COMPONENT_FILENAME("foo_quark.dll")

// Installer compatibility check. Older DLLs have no v5 export.
extern "C" __declspec(dllexport) unsigned foo_quark_library_schema_v5() noexcept { return 5; }

namespace foo_quark {

#ifdef FOO_QUARK_INTEGRATION_FIXTURE
std::unique_ptr<quark::Client> fixture_client(const std::filesystem::path& path);
#endif

const std::filesystem::path& data_directory() {
    static const auto path = [] {
        pfc::string8 native;
        if (!filesystem::g_get_native_path(core_api::get_profile_path(), native)) {
            throw exception_io("无法取得 foobar2000 本地配置目录。");
        }
        return std::filesystem::u8path(native.get_ptr()) / L"foo_quark";
    }();
    return path;
}

library::Library& music_library() {
    static library::Library store(data_directory() / L"library.sqlite3");
    return store;
}

quark::Client& drive_client() {
#ifdef FOO_QUARK_INTEGRATION_FIXTURE
    static auto client = fixture_client(data_directory());
    return *client;
#else
    static quark::Client client(data_directory());
    return client;
#endif
}

std::string media_uri(const library::Source& source) {
    auto path = source.path;
    auto extension = path.name.substr(path.name.rfind('.'));
    for (auto& ch : extension) {
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    }
    path.name = extension == ".cue" ? "audio.qcue" : "audio" + extension;
    return library::make_track_uri(path);
}

}  // namespace foo_quark
