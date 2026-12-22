#include "library/library.h"

#include <iostream>

int wmain(int argc, wchar_t** argv) {
    namespace lib = foo_quark::library;
    if (argc != 2) return 2;
    const std::filesystem::path path(argv[1]);
    if (!std::filesystem::is_regular_file(path.parent_path().parent_path().parent_path() / L"portable_mode_enabled") ||
        std::filesystem::exists(path)) {
        std::cerr << "Use a fresh portable fixture database under <portable>/profile/foo_quark.\n";
        return 2;
    }
    try {
        lib::Library library(path);
        const auto first = library.create_playlist("夜间试听 · FLAC");
        const auto second = library.create_playlist("原声辑测试");
        library.create_playlist("待整理");
        constexpr const char* titles[] = {"雾海", "山间回声", "凌晨列车", "陌生海岸"};
        std::vector<lib::Source> sources;
        for (std::size_t i = 0; i < std::size(titles); ++i) {
            sources.push_back({{"default", "fixture_" + std::to_string(i + 1), std::string(titles[i]) + ".flac"},
                "0", 48 * 1024 * 1024, 1766777368000});
        }
        library.add_tracks(first, sources);
        library.add_entries(second, {{"default", "fixture_4", 0}, {"default", "fixture_2", 0}});
        for (std::size_t i = 0; i < sources.size(); ++i) {
            const lib::TrackRef ref{"default", sources[i].path.fid, 0};
            library.set_tags(ref, {titles[i], "合成音频 · 测试", "隔离演示", {}});
            library.set_rating(ref, i % 2 ? 3 : 4);
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
