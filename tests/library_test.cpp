#include "library/library.h"

#include <sqlite3.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <thread>

namespace fs = std::filesystem;
using namespace foo_quark::library;

namespace {

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename Operation>
void expect_failure(Operation&& operation, const char* message) {
    try {
        operation();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error(message);
}

class TestFiles {
public:
    TestFiles() {
        std::random_device random;
        const auto temp = fs::temp_directory_path();
        for (int attempt = 0; attempt < 16; ++attempt) {
            const auto serial = std::to_string(random());
            dir = temp / (u8"foo_quark-library-" + std::u8string(serial.begin(), serial.end()) + u8"-音乐");
            if (fs::create_directory(dir)) {
                database = dir / "work.sqlite";
                backup = dir / u8"云端列表 #%.sqlite";
                invalid = dir / "invalid.sqlite";
                broken = dir / "broken.sqlite";
                return;
            }
        }
        throw std::runtime_error("Could not allocate a new test directory");
    }
    ~TestFiles() {
        std::error_code ignored;
        fs::remove_all(dir, ignored);
    }

    fs::path database, backup, invalid, broken;
private:
    fs::path dir;
};

void test_uri() {
    const TrackPath path{"slot-F02", "fid_9", "高解析 #1 + 100% 🎵.FLAC"};
    const auto uri = make_track_uri(path);
    const auto parsed = parse_track_uri(uri);
    expect(parsed && parsed->name == path.name && parsed->fid == path.fid && parsed->account == path.account,
        "UTF-8 URI did not roundtrip");
    expect(uri.find("%23") != std::string::npos && uri.find("%25") != std::string::npos,
        "Reserved filename characters must be escaped");
    expect(uri.substr(uri.size() - 5) == ".FLAC", "Extensions must stay visible to the host");
    for (const auto* bad : {"quark://slot/fid/a%2fb.flac", "quark://slot/fid/a%5cb.flac",
        "quark://slot/fid/a%00b.flac", "quark://slot/fid/x%E0%80%80.flac", "quark://slot/fid/x%Q0.flac",
        "quark://slot/fid/x.flac?a=1", "quark://slot/fid/x.flac#part", "quark://slot/fid/a/b.wav",
        "quark://slot/../a.flac", "quark://slot%2D/fid/a.flac", "quark://slot/fid/.flac",
        "quark://slot/fid/track.txt", "https://slot/fid/track.flac"}) {
        expect(!parse_track_uri(bad), "Accepted a malformed music URI");
    }
    expect_failure([] { make_track_uri({"slot", "id", "parent/song.flac"}); }, "Accepted a path as a filename");
}

void expect_playlist(const Library& library, Id playlist, const std::vector<Id>& expected) {
    std::vector<Id> actual;
    for (const auto& entry : library.playlist_entries(playlist)) actual.push_back(entry.id);
    expect(actual == expected, "Playlist entry order or identity did not match");
}

void fixture_update(const fs::path& path, const char* sql) {
    sqlite3* db = nullptr;
    const auto utf8 = path.u8string();
    const int opened = sqlite3_open(reinterpret_cast<const char*>(utf8.c_str()), &db);
    const int updated = opened == SQLITE_OK ? sqlite3_exec(db, sql, nullptr, nullptr, nullptr) : opened;
    sqlite3_close(db);
    expect(updated == SQLITE_OK, "Could not update the SQLite fixture");
}

void test_library() {
    const TestFiles files;
    constexpr std::int64_t large_file = 5LL << 30;
    const Source hi_res{{"acctA", "live_1", "现场 #1.FLAC"}, "library", large_file, 1720000000999};
    const Source second{{"acctA", "live_2", "Live 2.dsf"}, "0", 8192, 1720000000000};
    const Source another_account{{"acctB", "live_1", "Different account.wav"}, "0", 1024, 1720010000000};
    Id archive = 0, living = 0, first = 0, second_id = 0, duplicate = 0, cue = 0;
    {
        Library library(files.database);
        expect(library.playlists().empty(), "Fresh library is not empty");
        expect(library.state().cache_mib == 512, "Default cache is not 512 MiB");
        living = library.create_playlist("今日");
        archive = library.create_playlist("准备归档");
        library.rename_playlist(archive, "收藏曲目");
        library.move_playlist(archive, 0);

        const auto ids = library.add_tracks(living, {hi_res, second, hi_res});
        expect(ids.size() == 3 && ids.front() != ids.back(), "Duplicate imports need distinct entry IDs");
        first = ids[0];
        second_id = ids[1];
        duplicate = ids[2];
        cue = library.add_entries(archive, {{"acctA", "live_1", 7}}).front();
        library.move_entry(living, duplicate, 0);
        expect_playlist(library, living, {duplicate, first, second_id});

        library.upsert_sources({another_account});
        library.set_metadata("acctA", "live_1", {"现场首演", "Test Artist", "Album 100%", ""});
        library.set_category("acctA", "live_1", "现场");
        library.set_favorite("acctA", "live_1", true);
        library.set_rating({"acctA", "live_1"}, 5);
        library.set_rating({"acctA", "live_1", 7}, 4);
        library.record_play({"acctA", "live_1", 7});
        library.record_play({"acctA", "live_2"});
        library.save_state({true, living, first, 768, 12345, 2});

        auto stale = hi_res;
        stale.modified--;
        stale.size = 2048;
        library.upsert_sources({stale});

        const Source transient{{"acctA", "transient", "Transient.ape"}, "0", 16, 0};
        auto invalid = transient;
        invalid.path.fid = "malformed/fid";
        expect_failure([&] { library.add_tracks(living, {transient, invalid}); }, "Invalid bulk add succeeded");
        expect(!library.find_track("acctA", "transient"), "Partial bulk add wrote a source");
        expect_playlist(library, living, {duplicate, first, second_id});
        expect_failure([&] { library.move_entries(living, archive, {first, cue}); }, "Invalid bulk move succeeded");
        expect_playlist(library, living, {duplicate, first, second_id});
        expect(library.state().entry_id == first, "Failed move erased a valid selection");

        library.backup(files.backup);
        expect_failure([&] { library.backup(files.backup); }, "Backup overwrote an existing file");
    }

    Library library(files.database);
    const auto playlists = library.playlists();
    expect(playlists.size() == 2 && playlists[0].id == archive && playlists[0].name == "收藏曲目" &&
        playlists[1].id == living, "Playlist names or order failed to survive reopen");
    expect_playlist(library, living, {duplicate, first, second_id});
    const auto snapshot = library.state();
    expect(snapshot.cloud_workspace && snapshot.playlist_id == living && snapshot.entry_id == first &&
        snapshot.cache_mib == 768 && snapshot.playback_position_ms == 12345 && snapshot.scroll_row == 2,
        "Workspace selection or preferences failed to survive reopen");
    const auto track = library.find_track("acctA", "live_1");
    expect(track && track->source.size == large_file && track->source.parent == "library" &&
        track->source.modified == hi_res.modified && track->metadata.category == "现场" && track->favorite,
        "Size, source version, parent or user metadata failed to survive reopen");
    expect(library.search("test artist", true).size() == 1 && library.search("100%").size() == 1 &&
        library.search("现场").size() == 1 && library.search("%").size() == 1,
        "Metadata search missed a literal title, artist, category or album match");
    expect(library.rating({"acctA", "live_1"}) == 5 && library.rating({"acctA", "live_1", 7}) == 4,
        "Whole-file or subsong rating failed to survive reopen");
    const auto history = library.history(2);
    expect(history.size() == 2 && history[0].track.source.path.fid == "live_2" && history[1].subsong == 7,
        "Playback history or cue subsong failed to survive reopen");
    expect(library.find_track("acctB", "live_1")->source.path.name == another_account.path.name,
        "Two accounts with the same FID were conflated");

    library.move_entries(living, archive, {first, second_id});
    expect_playlist(library, living, {duplicate});
    expect_playlist(library, archive, {cue, first, second_id});
    expect(library.state().playlist_id == living && library.state().entry_id == 0,
        "Moving the selected entry left the state pointing into a different list");
    library.remove_entries(living, {duplicate});
    library.remove_playlist(living);
    expect(library.state().playlist_id == 0 && library.state().entry_id == 0 && library.state().scroll_row == -1,
        "Removing the selected list left invalid workspace state");
    expect(library.find_track("acctA", "live_1").has_value(), "Removing an entry discarded its music index");

    std::ofstream(files.invalid, std::ios::binary) << "not SQLite";
    expect_failure([&] { library.restore(files.invalid); }, "Accepted an unrelated file as a backup");
    fs::copy_file(files.backup, files.broken);
    fixture_update(files.broken, "PRAGMA foreign_keys = OFF; UPDATE entries SET fid = 'missing-source'");
    expect_failure([&] { library.restore(files.broken); }, "Accepted an orphaned entry in a backup");
    expect_playlist(library, archive, {cue, first, second_id});
    expect(library.playlists().size() == 1, "A failed restore partially deleted the current lists");
    library.restore(files.backup);
    expect_playlist(library, living, {duplicate, first, second_id});
    expect(library.playlist_entries(archive).front().subsong == 7 && library.state().entry_id == first,
        "Backup restore did not restore the cue entry and workspace selection");
}

void test_concurrent_import() {
    const TestFiles files;
    Library first(files.database), second(files.database);
    const auto playlist = first.create_playlist("Concurrent");
    std::exception_ptr background_error;
    std::thread background([&] {
        try {
            second.add_tracks(playlist, {{{"acctA", "first", "First.flac"}, "0", 64, 0}});
        } catch (...) {
            background_error = std::current_exception();
        }
    });
    std::exception_ptr foreground_error;
    try {
        first.add_tracks(playlist, {{{"acctA", "second", "Second.mp3"}, "0", 32, 0}});
    } catch (...) {
        foreground_error = std::current_exception();
    }
    background.join();
    if (foreground_error) std::rethrow_exception(foreground_error);
    if (background_error) std::rethrow_exception(background_error);
    expect(first.playlist_entries(playlist).size() == 2, "Concurrent writer lost an entry");
}

void test_subsongs() {
    const TestFiles files;
    Id playlist = 0, cue = 0, tail = 0, third_subsong_id = 0;
    const Source source{{"account", "album", "Album.flac"}, "folder", 256, 99};
    const TrackRef first{"account", "album", 0}, second{"account", "album", 2}, third{"account", "album", 3};
    {
        Library library(files.database);
        playlist = library.create_playlist("CUE");
        const auto ids = library.add_tracks(playlist, {source, {{"account", "after", "After.mp3"}, "0", 64, 0}});
        cue = ids[0];
        tail = ids[1];
        library.set_category("account", "album", "Collection");
        library.set_tags(first, {"First", "Artist", "Album", "Ignored scan category"});
        library.set_tags(second, {"Second", "", "", ""});
        library.save_state({true, playlist, cue});
        expect_failure([&] { library.replace_imported_subsongs(playlist, cue, {first, first}); },
            "Duplicate subsong expanded a playlist");
        expect_playlist(library, playlist, {cue, tail});
        library.replace_imported_subsongs(playlist, cue, {first, second, third});
        library.replace_imported_subsongs(playlist, cue, {first, second, third});
        const auto entries = library.playlist_entries(playlist);
        expect(entries.size() == 4 && entries[0].id == cue && entries[1].subsong == 2 &&
            entries[2].subsong == 3 && entries[3].id == tail,
            "Expansion changed neighboring entries or expanded twice");
        third_subsong_id = entries[2].id;
        expect(entries[1].track.metadata.title == "Second" && entries[1].track.metadata.artist == "Artist" &&
            entries[2].track.metadata.title == "First" && entries[2].track.metadata.category == "Collection",
            "Subsong tags did not preserve category or fall back to source tags");
        expect(library.state().entry_id == cue, "Expansion replaced the selected row identity");
        library.record_play(second);
        library.backup(files.backup);
    }
    const char legacy[] = "DROP TABLE track_ratings; DROP TABLE cue_targets; DROP TABLE cue_sheets; "
        "DROP TABLE cover_cache; DROP TABLE scan_sources; "
        "DROP TABLE subsong_tags; ALTER TABLE entries DROP COLUMN subsong_expanded; PRAGMA user_version = 1";
    fs::copy_file(files.backup, files.broken);
    fixture_update(files.broken, legacy);
    fixture_update(files.database, legacy);
    Library library(files.database);
    expect(library.playlist_entries(playlist)[1].track.metadata.title == "First",
        "Version 1 migration did not retain source metadata");
    library.restore(files.backup);
    expect(library.history(1).front().track.metadata.title == "Second", "Subsong history lost its title on restore");
    expect(library.playlist_entries(playlist)[2].id == third_subsong_id,
        "Backup failed to preserve expanded subsong entry IDs");
    library.replace_imported_subsongs(playlist, cue, {first, second, third});
    expect(library.playlist_entries(playlist).size() == 4, "Backup failed to preserve expansion status");
    library.restore(files.broken);
    expect(library.playlist_entries(playlist)[1].track.metadata.title == "First",
        "Version 1 backup did not restore compatible source metadata");
}

void test_external_cue() {
    const TestFiles files;
    const Source cue{{"account", "disc", "Album.CUE"}, "dir", 137, 42};
    const Source audio{{"account", "flac", "Album Part 1.FLAC"}, "dir", 16384, 99};
    const Source second{{"account", "mp3", "Album Part 2.mp3"}, "dir", 4096, 97};
    const CueSheet sheet{cue,
        "TITLE \"Album\"\r\nFILE \"track-1.flac\" WAVE\r\n  TRACK 01 AUDIO\r\n    INDEX 01 00:00:00\r\n"
        "FILE \"track-2.mp3\" MP3\r\n  TRACK 02 AUDIO\r\n    INDEX 01 00:00:00\r\n",
        {{"track-1.flac", audio}, {"track-2.mp3", second}}};
    Id playlist = 0;
    {
        Library library(files.database);
        playlist = library.create_playlist("External cue");
        library.store_cue(sheet);
        const auto cue_entry = library.add_entries(playlist, {{"account", "disc", 1}}).front();
        library.save_state({true, playlist, cue_entry});
        auto bad = sheet;
        bad.targets[1].source.parent = "another_folder";
        expect_failure([&] { library.store_cue(bad); }, "Accepted a cross-directory CUE");
        bad = sheet;
        bad.targets[1].source.path.account = "another_account";
        expect_failure([&] { library.store_cue(bad); }, "Accepted a cross-account CUE");
        bad = sheet;
        bad.targets[0].basename = "../track-1.flac";
        expect_failure([&] { library.store_cue(bad); }, "Accepted a relative path in a CUE alias");
        bad = sheet;
        bad.text += "FILE \"track-3.flac\" WAVE\r\n";
        expect_failure([&] { library.store_cue(bad); }, "Accepted a FILE without a mapping");
        expect(library.cue_source("account", "disc", "track-2.mp3")->path.fid == "mp3",
            "Failed CUE write replaced an existing mapping");
        library.backup(files.backup);
    }
    {
        Library library(files.database);
        const auto restored_text = library.cue_text("account", "disc");
        expect(restored_text && *restored_text == sheet.text, "CUE content changed on reopen");
        const auto target = library.cue_source("account", "disc", "track-1.flac");
        expect(target && target->path.fid == "flac" && target->parent == "dir" && target->size == audio.size &&
            !library.cue_source("account", "disc", "../track-1.flac") &&
            !library.cue_source("another_account", "disc", "track-1.flac"), "CUE alias resolution used an unsafe source");
        auto moved = audio;
        moved.parent = "another_folder";
        moved.modified++;
        library.upsert_sources({moved});
        expect(!library.cue_source("account", "disc", "track-1.flac"), "CUE resolved a moved media file");

        fs::copy_file(files.backup, files.broken);
        fixture_update(files.broken, "UPDATE cue_sheets SET text = 'FILE \"C:\\external.flac\" WAVE'");
        expect_failure([&] { library.restore(files.broken); }, "Accepted a saved CUE with an absolute path");
        expect(library.playlist_entries(playlist).size() == 1 && library.cue_text("account", "disc") == restored_text,
            "Failed CUE restore removed existing state");
    }

    fs::copy_file(files.backup, files.invalid);
    const char legacy[] = "DROP TABLE cover_cache; DROP TABLE scan_sources; "
        "DROP TABLE track_ratings; DROP TABLE cue_targets; DROP TABLE cue_sheets; PRAGMA user_version = 2";
    fixture_update(files.invalid, legacy);
    fixture_update(files.database, legacy);
    Library library(files.database);
    expect(library.playlist_entries(playlist).size() == 1 && !library.cue_text("account", "disc"),
        "Version 2 database did not migrate");
    library.restore(files.backup);
    expect(library.cue_text("account", "disc") == sheet.text &&
        library.cue_source("account", "disc", "track-1.flac")->path.fid == "flac",
        "Backup failed to preserve the CUE sheet and reference");
    library.restore(files.invalid);
    expect(library.playlist_entries(playlist).size() == 1 && !library.cue_text("account", "disc"),
        "Version 2 backup failed to restore");
}

void test_native_playlist_projection() {
    const TestFiles files;
    Library library(files.database);
    const TrackRef a{"account", "a"}, b{"account", "b"}, c{"account", "c"}, part{"account", "b", 7};
    const auto main = library.create_playlist("Main");
    const auto archive = library.create_playlist("Archive");
    const auto ids = library.add_tracks(main, {
        {{"account", "a", "A.flac"}, "0", 64, 1},
        {{"account", "a", "A.flac"}, "0", 64, 1},
        {{"account", "b", "B.flac"}, "0", 128, 1},
    });
    const auto archived = library.add_entries(archive, {a}).front();
    const auto cue_entry = library.add_entries(main, {part}).front();
    library.upsert_sources({{{"account", "c", "C.flac"}, "0", 256, 1}});
    library.save_state({true, main, ids[1], 512, 5000, 2});
    const auto baseline = library.playlist_projection();
    const std::vector<PlaylistProjection> edits{
        {archive, "Archive renamed", {a, b}},
        {main, "Main", {part, a, c, a}},
        {-1, "New playlist", {c}},
    };
    std::vector<PlaylistProjection> result;
    expect(library.sync_playlist_projection(baseline, edits, &result), "Valid native edits were rejected");
    expect(result.size() == 3 && result[2].id > archive && library.playlist_projection() == result,
        "Projection did not assign or preserve playlist IDs");
    expect_playlist(library, archive, {archived, ids[2]});
    const auto updated_main = library.playlist_entries(main);
    expect(updated_main[0].id == cue_entry && updated_main[0].subsong == 7 &&
        updated_main[1].id == ids[0] && updated_main[3].id == ids[1] && library.state().entry_id == ids[1] &&
        library.state().playback_position_ms == 5000, "Projection changed a retained duplicate or selection");
    expect(!library.sync_playlist_projection(baseline, edits), "A stale projection overwrote newer edits");
    auto invalid = result;
    invalid[0].name = "This rename must roll back";
    invalid[1].tracks.push_back({"account", "missing"});
    expect_failure([&] { library.sync_playlist_projection(result, invalid); },
        "Projection accepted an unknown file ID");
    expect(library.playlist_projection() == result, "A failed sync committed partial changes");

    {
        Library concurrent(files.database);
        concurrent.add_entries(main, {part});
        expect(!library.sync_playlist_projection(result, edits),
            "A native edit overwrote a concurrent import in a separate connection");
        result = library.playlist_projection();
    }

    auto removed = result;
    removed[1].tracks.pop_back();
    removed[1].tracks.pop_back();
    removed.pop_back();
    expect(library.sync_playlist_projection(result, removed), "Native playlist removal was rejected");
    expect(library.state().entry_id == 0 && library.state().playback_position_ms == -1 &&
        library.find_track("account", "a") && library.find_track("account", "c"),
        "Removing a selected entry left a stale cursor or removed the source index");

    library.set_rating(a, 2);
    library.set_rating({"account", "a", 7}, 4);
    expect_failure([&] { library.set_rating(a, 6); }, "Accepted a six-star rating");
    library.backup(files.backup);
    library.set_rating(a, 0);
    expect(library.rating(a) == 0, "Clearing a rating did not restore the default");
    library.restore(files.backup);
    expect(library.playlist_projection() == removed && library.rating(a) == 2 &&
        library.rating({"account", "a", 7}) == 4, "Backup lost native edits or ratings");
    fs::copy_file(files.backup, files.broken);
    fixture_update(files.broken, "DROP TABLE cover_cache; DROP TABLE scan_sources; "
        "DROP TABLE track_ratings; PRAGMA user_version = 3");
    library.restore(files.broken);
    expect(library.playlist_projection() == removed && library.rating(a) == 0 &&
        library.rating({"account", "a", 7}) == 0, "Opening a v3 snapshot failed or kept unrelated ratings");
    Library migrated(files.broken);
    migrated.set_rating(a, 3);
    expect(migrated.rating(a) == 3 && migrated.playlist_projection() == removed,
        "Version 3 database migration lost existing lists or did not add ratings");
}

void test_v5_migration() {
    const TestFiles files;
    const Source media{{"account", "image", "Disc.wav"}, "album", 65536, 12};
    const Source cue{{"account", "sheet", "Disc.cue"}, "album", 256, 14};
    const CueSheet sheet{cue, "\xef\xbb\xbf" "FILE \"track-1.wav\" WAVE\r\n"
        "  TRACK 01 AUDIO\r\n    INDEX 01 00:00:00\r\n", {{"track-1.wav", media}}};
    const TrackRef first{"account", "sheet", 1}, second{"account", "image", 0};
    Id playlist = 0, entry = 0;
    std::vector<PlaylistProjection> projection;
    {
        Library library(files.database);
        library.store_cue(sheet);
        playlist = library.create_playlist("迁移");
        const auto other = library.create_playlist("收藏");
        library.move_playlist(other, 0);
        entry = library.add_entries(playlist, {first, second, first}).front();
        library.add_entries(other, {second});
        library.set_rating(first, 4);
        library.set_favorite("account", "sheet", true);
        library.record_play(first);
        library.save_state({true, playlist, entry, 512, 1000, 4});
        projection = library.playlist_projection();
    }
    fixture_update(files.database, "DROP TABLE scan_sources; DROP TABLE cover_cache; "
        "PRAGMA journal_mode=WAL; PRAGMA user_version=4");
    const auto backups = files.database.parent_path() / "schema-backups";
    const auto count_backups = [&] {
        return std::distance(fs::directory_iterator(backups), fs::directory_iterator());
    };
    const auto verify = [&](const Library& library) {
        expect(library.playlist_projection() == projection && library.state().entry_id == entry &&
            library.rating(first) == 4 && library.search("", true).size() == 1 &&
            library.history(5).size() == 1 && library.history(5).front().subsong == 1 &&
            library.cue_text("account", "sheet") == sheet.text &&
            library.cue_source("account", "sheet", "track-1.wav")->path.fid == "image",
            "Migration changed v4 user data");
    };
    {
        Library migrated(files.database);
        verify(migrated);
        expect(count_backups() == 1, "Missing full pre-v5 snapshot");
        Library again(files.database);
        verify(again);
        expect(count_backups() == 1, "Reopening v5 created another migration backup");
        Library restored(files.invalid);
        restored.restore(fs::directory_iterator(backups)->path() / "library.sqlite3");
        verify(restored);

        const ScanSnapshot scan{cue, {media}, {{1, 123.25, {{"artist", {"A", "B"}}, {"album", {"CD"}}},
            {{"samplerate", {"96000"}}, {"bitspersample", {"24"}}}}}};
        expect(migrated.save_scan(scan), "v5 scan write failed");
        migrated.scan_failed(cue, "network");
        expect(again.scan_snapshot(cue)->tracks == scan.tracks, "Detailed metadata did not roundtrip");
        migrated.backup(files.backup);
        migrated.restore(files.backup);
        expect(migrated.scan_snapshot(cue)->tracks == scan.tracks &&
            migrated.playlist_entries(playlist).front().track.metadata.artist == "A; B",
            "Detailed metadata restore lost fields or summaries");
        fs::copy_file(files.backup, files.broken);
        fixture_update(files.broken, "UPDATE scan_sources SET payload='[]'");
        expect_failure([&] { migrated.restore(files.broken); }, "Restore accepted malformed music metadata");
        expect(migrated.scan_snapshot(cue)->tracks == scan.tracks && migrated.rating(first) == 4,
            "Invalid metadata restore changed the library");
        fs::remove(files.broken);
        auto altered = scan;
        altered.tracks.push_back(scan.tracks.front());
        expect_failure([&] { migrated.save_scan(altered); }, "Duplicate subsong was accepted");
        auto updated_media = media;
        ++updated_media.modified;
        again.upsert_sources({updated_media});
        expect(!migrated.scan_snapshot(cue) && !migrated.save_scan(scan), "Stale CUE target was accepted");

        CoverAsset cover{"image/jpeg", std::vector<std::uint8_t>(8 * 1024 * 1024, 0)};
        cover.bytes[0] = 0xff;
        cover.bytes[1] = 0xd8;
        cover.bytes[2] = 0xff;
        expect(migrated.save_cover(updated_media, cover), "Could not save the source cover");
        expect(!migrated.cover(media) && migrated.cover(updated_media)->bytes == cover.bytes,
            "Cover source version was not checked");
        for (int i = 0; i < 8; ++i) {
            Source image{{"account", "cover" + std::to_string(i), "Music.flac"}, "album", 4096, 12};
            migrated.upsert_sources({image});
            expect(migrated.save_cover(image, cover), "Could not fill bounded cover cache");
        }
        expect(!migrated.cover(updated_media), "Cover payload exceeded the library cap");
        verify(migrated);
    }
    const auto original = fs::directory_iterator(backups)->path() / "library.sqlite3";
    fs::copy_file(original, files.broken);
    fixture_update(files.broken, "CREATE TABLE cover_cache(test INTEGER)");
    expect_failure([&] { Library migrate_broken(files.broken); }, "Migration did not surface a failed DDL");
    expect(count_backups() == 2, "Failure lost its pre-migration snapshot");
    // scan_sources was created immediately before the injected collision.
    fixture_update(files.broken, "CREATE TABLE scan_sources(test INTEGER); DROP TABLE scan_sources; DROP TABLE cover_cache");
    Library repaired(files.broken);
    verify(repaired);
    expect(count_backups() == 3, "Failed upgrade changed user_version");
}

}  // namespace

int main() {
    try {
        test_uri();
        test_library();
        test_concurrent_import();
        test_subsongs();
        test_external_cue();
        test_native_playlist_projection();
        test_v5_migration();
        std::cout << "foo_quark library tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
