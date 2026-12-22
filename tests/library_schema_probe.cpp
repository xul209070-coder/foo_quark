#include "../src/library/library.h"

#include <iostream>
#include <string_view>

int wmain(int argc, wchar_t** argv) {
    using namespace foo_quark::library;
    if (argc != 3) return 2;
    const std::wstring_view action = argv[1];
    const std::filesystem::path database(argv[2]);
    if (database.filename() != L"library.sqlite3" ||
        !std::filesystem::is_regular_file(database.parent_path() / L".foo-quark-schema-fixture")) return 2;
    if (action != L"seed" && action != L"verify" && action != L"edit") return 2;
    if (std::filesystem::exists(database) == (action == L"seed")) return 2;
    try {
        Library library(database);
        if (action == L"seed") {
            const Source audio{{"fixture", "audio", "Disc.wav"}, "folder", 65536, 1};
            const Source cue{{"fixture", "cue", "Disc.cue"}, "folder", 1024, 2};
            library.store_cue({cue, "\xef\xbb\xbf" "FILE \"track-1.wav\" WAVE\r\n"
                "  TRACK 01 AUDIO\r\n    INDEX 01 00:00:00\r\n", {{"track-1.wav", audio}}});
            const auto first = library.create_playlist("Cloud");
            const auto second = library.create_playlist("Archive");
            const TrackRef part{"fixture", "cue", 1};
            const auto ids = library.add_entries(first, {part, {"fixture", "audio", 0}, part});
            library.move_playlist(second, 0);
            library.set_rating(part, 4);
            library.set_favorite("fixture", "cue", true);
            library.record_play(part);
            library.save_state({true, first, ids.front(), 512, 1000, 5});
        }
        if (action == L"edit") library.create_playlist("v5-only edit");
        std::cout << "schema probe success\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
