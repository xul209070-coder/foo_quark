#include "metadata.h"
#include "import_music.h"
#include "browser_panel.h"
#include "music_download.h"
#include "playback.h"
#include "quark/http.h"
#include "external_cover.h"

#include <foobar2000/SDK/album_art.h>
#include <fstream>
#include <future>
#include <nlohmann/json.hpp>
#include <cstring>
#include <map>
#include <atomic>

namespace quark::detail {
struct ClientTestAccess {
    static std::unique_ptr<Client> make(const std::filesystem::path& path, std::unique_ptr<Transport> transport) {
        return std::unique_ptr<Client>(new Client(path, std::move(transport)));
    }
};
}

namespace foo_quark {
namespace {

using namespace quark::detail;
using nlohmann::json;

class Reply : public Response {
public:
    Reply(unsigned status, std::string bytes, Headers fields = {})
        : status_(status), bytes_(std::move(bytes)), fields_(std::move(fields)) {}
    unsigned status() const noexcept override { return status_; }
    std::vector<std::string> headers(std::string_view name) const override {
        for (const auto& [key, value] : fields_) if (key == name) return {value};
        return {};
    }
    std::size_t read(void* out, std::size_t size, const quark::Cancel& cancel, Clock::time_point) override {
        check_cancel(cancel);
        size = (std::min)(size, bytes_.size() - cursor_);
        std::memcpy(out, bytes_.data() + cursor_, size);
        cursor_ += size;
        return size;
    }
private:
    unsigned status_;
    std::string bytes_;
    Headers fields_;
    std::size_t cursor_ = 0;
};

class FixtureTransport : public Transport {
public:
    explicit FixtureTransport(const std::filesystem::path& path)
        : ui_fixture_(std::filesystem::is_regular_file(path.parent_path() / L"fixture-browser")) {
        std::ifstream file(path, std::ios::binary);
        bytes_.assign(std::istreambuf_iterator<char>(file), {});
        if (bytes_.empty()) throw std::runtime_error("Missing fixture audio");
        for (const auto& test : {"cbr.mp3", "vbr.mp3", "hires.wav", "aac.m4a", "external-art.png"}) {
            std::ifstream input(path.parent_path() / test, std::ios::binary);
            if (input) samples_[test].assign(std::istreambuf_iterator<char>(input), {});
        }
    }
    std::unique_ptr<Response> send(const Request& req, const quark::Cancel& cancel, Clock::time_point) override {
        check_cancel(cancel);
        if (req.url.find("/config?") != std::string::npos) return object(json::object());
        if (req.url.find("/file/sort?") != std::string::npos) {
            if (req.url.find("pdir_fid=cover_parent") != std::string::npos) {
                return object({{"list", json::array({
                    {{"fid","cover_disc"},{"file_name","Disc 1"},{"file",false}},
                    {{"fid","back"},{"file_name","Back.jpg"},{"file",true},{"size",400},{"updated_at",1700000000000LL}},
                    {{"fid","external-art"},{"file_name","封面.PNG"},{"file",true},
                        {"size",samples_.at("external-art.png").size()},{"updated_at",1700000000000LL}}
                })}});
            }
            if (req.url.find("pdir_fid=cover_disc") != std::string::npos)
                return object({{"list", json::array({{{"fid","art-track"},{"file_name","Album.wav"},{"file",true},
                    {"size",samples_.at("hires.wav").size()},{"updated_at",1700000000000LL}}})}});
            if (req.url.find("pdir_fid=sample_album") != std::string::npos) {
                return object({{"list", json::array({{{"fid", "track"}, {"file_name", "Fixture.flac"},
                    {"file", true}, {"size", bytes_.size()}, {"updated_at", 1700000000000LL}},
                    {{"fid", "sheet"}, {"file_name", "Fixture.cue"}, {"file", true},
                        {"size", fixture_cue.size()}, {"updated_at", 1700000000000LL}},
                    {{"fid", "other_format"}, {"file_name", "Data.iso"}, {"file", true},
                        {"size", 2048}, {"updated_at", 1700000000000LL}}})}});
            }
            if (req.url.find("pdir_fid=sample_artist") != std::string::npos) {
                return object({{"list", json::array({{{"fid", "sample_album"}, {"file_name", "Album"}, {"file", false}}})}});
            }
            if (ui_fixture_) {
                auto rows = json::array();
                if (req.url.find("pdir_fid=fixture_dir") != std::string::npos) {
                    for (int i = 1; i <= 10; ++i) {
                        rows.push_back({{"fid", "browser_" + std::to_string(i)},
                            {"file_name", "合成曲目 " + std::to_string(i) + ".flac"}, {"file", true},
                            {"size", bytes_.size()}, {"updated_at", 1700000000000LL}});
                    }
                } else {
                    rows.push_back({{"fid", "fixture_dir"}, {"file_name", "合成音乐"}, {"file", false}});
                }
                return object({{"list", std::move(rows)}});
            }
            return object({{"list", json::array({{{"fid", "track"}, {"file_name", "Fixture.flac"},
                {"file", true}, {"size", bytes_.size()}, {"updated_at", 1700000000000LL}},
                {{"fid", "sheet"}, {"file_name", "Fixture.cue"}, {"file", true},
                    {"size", fixture_cue.size()}, {"updated_at", 1700000000000LL}}})}});
        }
        if (req.url.find("/file/download?") != std::string::npos) {
            const auto count = ++signatures_;
            const auto id = json::parse(req.body).at("fids").at(0).get<std::string>();
            return object(json::array({{{"download_url", "https://fixture.quark.cn/raw/" + id + "/" + std::to_string(count)}}}));
        }
        if (req.url.ends_with("/1")) return std::make_unique<Reply>(403, "");
        std::string_view data = req.url.find("/raw/sheet/") != std::string::npos ? fixture_cue : bytes_;
        static constexpr std::array<char, 2048> data_iso{};
        if (req.url.find("/raw/other_format/") != std::string::npos)
            data = std::string_view(data_iso.data(), data_iso.size());
        for (const auto& [name, sample] : samples_) {
            if (req.url.find("/raw/" + name.substr(0, name.find('.')) + "/") != std::string::npos) data = sample;
        }
        if (req.url.find("/raw/art-track/") != std::string::npos) data = samples_.at("hires.wav");
        if (req.url.find("/raw/back/") != std::string::npos) throw std::runtime_error("Back art was requested");
        for (const auto& [key, value] : req.headers) {
            if (key != "Range") continue;
            std::size_t first = 0, last = 0;
            if (sscanf_s(value.c_str(), "bytes=%zu-%zu", &first, &last) != 2
                || first > last || last >= data.size()) break;
            const auto count = last - first + 1;
            return std::make_unique<Reply>(206, std::string(data.substr(first, count)), Headers{
                {"Content-Range", "bytes " + std::to_string(first) + "-" + std::to_string(last) + "/" + std::to_string(data.size())},
                {"Content-Length", std::to_string(count)}, {"ETag", "\"fixture\""}});
        }
        throw std::runtime_error("Unexpected fixture request");
    }
private:
    static constexpr std::string_view fixture_cue = "TITLE \"Fixture CUE Album\"\r\n"
        "PERFORMER \"Fixture CUE Artist\"\r\nREM DATE 1998\r\nREM GENRE Rock\r\nFILE \"Fixture.flac\" WAVE\r\n"
        "TRACK 01 AUDIO\r\nTITLE \"Silent\"\r\nINDEX 01 00:00:00\r\n"
        "TRACK 02 AUDIO\r\nTITLE \"Tone\"\r\nINDEX 01 00:03:00\r\n";
    static std::unique_ptr<Response> object(json data) {
        return std::make_unique<Reply>(200, json{{"status", 200}, {"data", std::move(data)}}.dump());
    }
    std::string bytes_;
    std::map<std::string, std::string> samples_;
    bool ui_fixture_;
    std::atomic_uint signatures_{0};
};

std::filesystem::path fixture_path(std::wstring_view name) {
    return data_directory().parent_path() / name;
}

void expect(bool condition, const char* msg) {
    if (!condition) throw std::runtime_error(msg);
}

bool tone(const audio_chunk& chunk) {
    for (t_size i = 0; i < chunk.get_sample_count() * chunk.get_channels(); ++i) {
        if (std::abs(chunk.get_data()[i]) > 0.01) return true;
    }
    return false;
}

void test_decode(const library::Source& track) {
    const auto uri = media_uri(track);
    expect(uri == "quark://default/track/audio.flac", "Unexpected canonical track URI");
    auto& abort = fb2k::noAbort;
    input_decoder::ptr decoder;
    input_entry::g_open_for_decoding(decoder, {}, uri.c_str(), abort);
    const auto subsong = decoder->get_subsong(0);
    file_info_impl info;
    decoder->get_info(subsong, info, abort);
    expect(decoder->can_seek() && info.info_get_int("samplerate") == 96000
        && info.info_get_int("bitspersample") == 24, "Expected seekable 96 kHz 24-bit original audio");
    const auto tags = metadata::scan(track, abort);
    expect(tags.size() == 1 && tags.front().tags.title == "QuarkIntegrationFixture", "Unexpected metadata");
    decoder->initialize(subsong, 0, abort);
    audio_chunk_impl chunk;
    expect(decoder->run(chunk, abort) && !tone(chunk), "Expected silence before seek");
    decoder->seek(3, abort);
    expect(decoder->run(chunk, abort) && tone(chunk), "Expected tone after seek");
    const auto cover = metadata::front_cover(track, abort);
    expect(cover.size() > 8 && cover[0] == 0x89 && cover[1] == 'P', "Embedded PNG cover was not extracted");
}

void test_external_cue(const library::Source& source) {
    auto& abort = fb2k::noAbort;
    music_library().store_cue(*metadata::prepare_cue(source, abort));
    const auto songs = metadata::scan_registered(source, abort);
    expect(songs.size() == 2 && songs[0].tags.title == "Silent" && songs[1].tags.title == "Tone", "Expected two external CUE subsongs");
    input_decoder::ptr decoder;
    const auto uri = media_uri(source);
    input_entry::g_open_for_decoding(decoder, {}, uri.c_str(), abort);
    expect(decoder->get_file_stats(abort).m_size == filesystem::g_get_stats2(uri.c_str(), stats2_legacy, abort).m_size,
        "CUE decoder stats do not match the projected URI");
    const auto verify = [&](std::size_t i) {
        file_info_impl info;
        decoder->get_info(songs[i].index, info, abort);
        const auto tag = [&](const char* field) {
            const auto value = info.meta_get(field, 0);
            return std::string_view(value ? value : "");
        };
        expect(!info.info_get("referenced_file") && tag("title") == songs[i].tags.title && tag("album") == "Fixture CUE Album" &&
            tag("artist") == "Fixture CUE Artist" && tag("album artist") == "Fixture CUE Artist" &&
            tag("tracknumber") == (i ? "2" : "1") &&
            tag("date") == "1998" && tag("genre") == "Rock" && info.get_length() > 0,
            "CUE identity or grouping tags changed during native decode");
    };
    verify(1);
    audio_chunk_impl chunk;
    decoder->initialize(songs[1].index, input_flag_playback, abort);
    expect(decoder->run(chunk, abort) && tone(chunk), "External CUE resolved the wrong source or offset");
    input_decoder_v3::ptr pausable;
    expect(pausable &= decoder, "CUE decoder did not expose pause");
    pausable->set_pause(true);
    verify(1);
    pausable->set_pause(false);
    decoder->seek(0.3, abort);
    expect(decoder->run(chunk, abort) && tone(chunk), "External CUE seek failed");
    verify(1);
    decoder->initialize(songs[0].index, input_flag_playback, abort);
    verify(0);
    expect(decoder->run(chunk, abort) && !tone(chunk), "External CUE switch failed");
    const auto image = metadata::front_cover(source, abort);
    expect(image.size() > 8 && image[0] == 0x89, "CUE front cover did not resolve through the projected URI");
}

void test_directory_art(bool online) {
    auto& store = music_library();
    auto& client = drive_client();
    const library::Source track{{"default","art-track","Album.wav"}, "cover_disc",
        static_cast<library::Id>(std::filesystem::file_size(fixture_path(L"hires.wav"))), 1700000000000LL};
    const library::Source sheet{{"default","art-sheet","Album.cue"}, "cover_disc", 100, 1700000000000LL};
    std::ifstream file(fixture_path(L"external-art.png"), std::ios::binary);
    const std::vector<std::uint8_t> expected{std::istreambuf_iterator<char>(file), {}};
    if (online) {
        const auto listing = client.list("cover_parent");
        artwork::observe_folders("cover_parent", listing);
        store.upsert_sources({track});
        store.store_cue({sheet,
            "\xef\xbb\xbf" "FILE \"track-1.wav\" WAVE\r\nTRACK 01 AUDIO\r\nINDEX 01 00:00:00\r\n",
            {{"track-1.wav", track}}});
    }
    const auto before = client.transfer_stats();
    const auto outcome = std::async(std::launch::async, [&] {
        auto& abort = fb2k::noAbort;
        const auto normal = artwork::front(track.path, "", abort);
        expect(normal == expected, "Disc did not inherit the verified parent folder's front cover");
        const auto cue_art = metadata::front_cover(sheet, abort);
        expect(cue_art == expected, "Projected qcue extractor did not return the directory cover");
        metadb_handle_ptr projected;
        const auto path = media_uri(sheet);
        metadb::get()->handle_create(projected, make_playable_location(path.c_str(), 1));
        metadb_handle_list items;
        items.add_item(projected);
        pfc::list_single_ref_t<GUID> front_id(album_art_ids::cover_front);
        const auto native = album_art_manager_v2::get()->open(items, front_id, abort);
        const auto artwork = native->query(album_art_ids::cover_front, abort);
        expect(artwork->size() == expected.size() && !std::memcmp(artwork->data(), expected.data(), expected.size()),
            "Native album-art manager lost the external CUE front cover");
        expect(native->query_paths(album_art_ids::cover_front, abort)->get_count() > 0,
            "The host did not expose an origin for the foobox path-only artwork lookup");
        return cue_art.size();
    }).get();
    const auto after = client.transfer_stats();
    expect(after.bytes - before.bytes == (online ? outcome : 0),
        "The external cover was fetched repeatedly or playback audio was read for the artwork");
}

void test_identical_source(std::string filename, std::string id, unsigned rate) {
    auto& abort = fb2k::noAbort;
    const auto disk = data_directory().parent_path() / filename;
    const library::Source source{{drive_client().account_id(), std::move(id), filename}, "0",
        static_cast<std::int64_t>(std::filesystem::file_size(disk)), 1700000000000LL};
    music_library().upsert_sources({source});
    const auto cloud = media_uri(source);
    pfc::string8 local;
    const auto native = disk.u8string();
    filesystem::g_get_canonical_path((std::string("file://") + reinterpret_cast<const char*>(native.c_str())).c_str(), local);
    file_ptr a, b;
    filesystem::g_open_read(a, local.c_str(), abort);
    filesystem::g_open_read(b, cloud.c_str(), abort);
    std::array<std::uint8_t, 32768> left{}, right{};
    for (auto offset : {t_filesize(0), static_cast<t_filesize>(source.size / 2),
            static_cast<t_filesize>(source.size - 1), static_cast<t_filesize>(source.size)}) {
        a->seek(offset, abort);
        b->seek(offset, abort);
        const auto count_a = a->read(left.data(), left.size(), abort);
        const auto count_b = b->read(right.data(), right.size(), abort);
        expect(count_a == count_b && std::equal(left.begin(), left.begin() + count_a, right.begin()),
            "Same-file Range vs local mismatch");
    }
    a.release();
    b.release();
    input_decoder::ptr x, y;
    try { input_entry::g_open_for_decoding(x, {}, local.c_str(), abort); }
    catch (const std::exception& e) { throw std::runtime_error(std::string("Local decoder open: ") + e.what()); }
    try { input_entry::g_open_for_decoding(y, {}, cloud.c_str(), abort); }
    catch (const std::exception& e) { throw std::runtime_error(std::string("Cloud decoder open: ") + e.what()); }
    expect(x->get_subsong_count() == y->get_subsong_count(), "Same-file subsong mismatch");
    file_info_impl info_x, info_y;
    x->get_info(x->get_subsong(0), info_x, abort);
    y->get_info(y->get_subsong(0), info_y, abort);
    expect(info_x.get_length() == info_y.get_length() && info_y.info_get_int("samplerate") == rate,
        "Same-file duration or original sample rate mismatch");
    try { x->initialize(x->get_subsong(0), input_flag_playback, abort); }
    catch (const std::exception& e) { throw std::runtime_error(std::string("Local initialize: ") + e.what()); }
    try { y->initialize(y->get_subsong(0), input_flag_playback, abort); }
    catch (const std::exception& e) { throw std::runtime_error(std::string("Cloud initialize: ") + e.what()); }
    for (const auto seconds : {0.0, 0.3, 1.8}) {
        if (seconds > 0) { x->seek(seconds, abort); y->seek(seconds, abort); }
        audio_chunk_impl pcm_x, pcm_y;
        expect(x->run(pcm_x, abort) && y->run(pcm_y, abort), "Same-file native decoder failure");
        file_info_impl native_info, cloud_info;
        x->get_info(x->get_subsong(0), native_info, abort);
        y->get_info(y->get_subsong(0), cloud_info, abort);
        for (const char* key : {"title", "artist", "album"}) {
            const auto a = native_info.meta_get(key, 0), b = cloud_info.meta_get(key, 0);
            expect((!a && !b) || (a && b && std::string_view(a) == b), "Ordinary file tags changed during cloud playback");
        }
        expect(pcm_x.get_srate() == rate && pcm_y.get_srate() == rate &&
            pcm_x.get_sample_count() == pcm_y.get_sample_count() && pcm_x.get_channels() == pcm_y.get_channels() &&
            std::equal(pcm_x.get_data(), pcm_x.get_data() + pcm_x.get_sample_count() * pcm_x.get_channels(),
                pcm_y.get_data()), "Same-file PCM mismatch");
    }
}

void test_recursive_import() {
    const quark::File folder{"sample_artist", "Artist", true};
    threaded_process_status status;
    const auto imported = scan_import(drive_client().account_id(), "0", {folder}, {folder}, status, fb2k::noAbort);
    expect(imported.items.size() == 2 && imported.items[0].fid == "sheet" &&
        imported.items[0].subsong == 1 && imported.items[1].subsong == 2 && imported.skipped == 1,
        "Recursive import failed to suppress the CUE backing file or reject the diagnostic non-SACD ISO");
    const auto host = playlist_manager_v5::get();
    const auto active = host->get_active_playlist();
    const auto old_count = host->playlist_get_item_count(active);
    auto other = host->create_playlist("Isolated import by GUID", pfc_infinite, pfc_infinite);
    const auto target = host->playlist_get_guid(other);
    fixture_append_import(target, imported.items);
    fixture_append_import(target, imported.items);
    other = host->find_playlist_by_guid(target);
    expect(other != active && host->playlist_get_item_count(other) == 2 &&
        host->playlist_get_item_count(active) == old_count, "Import did not exclusively append to the target GUID");
    host->remove_playlist(other);
    bool rejected = false;
    try { fixture_append_import(target, imported.items); }
    catch (const std::runtime_error&) { rejected = true; }
    expect(rejected && host->playlist_get_item_count(active) == old_count,
        "Deleted import target fell back to another playlist");
}

constexpr GUID show_workspace = {0xfa18d1b2, 0x35de, 0x4eef, {0xb2, 0x06, 0x87, 0x05, 0x86, 0x30, 0x08, 0x16}};
constexpr GUID show_local = {0x095759ad, 0xd092, 0x41de, {0x88, 0x30, 0x00, 0xc6, 0x11, 0x45, 0x89, 0x67}};
constexpr GUID bridge_command = {0xa8da5e6f, 0x9b6b, 0x4863, {0x86, 0xae, 0xc1, 0x73, 0x0d, 0x51, 0x15, 0x8b}};
constexpr GUID detach_bridge = {0xc7191f1b, 0xb01a, 0x4ab6, {0x8d, 0xb4, 0x1b, 0xe9, 0x95, 0x19, 0x35, 0xf2}};

json read_json(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return json::parse(input);
}

void write_json(const std::filesystem::path& path, const json& data) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output << data.dump();
}

std::string playlist_guid(playlist_manager_v5& host, t_size index) {
    wchar_t buffer[39]{};
    expect(StringFromGUID2(host.playlist_get_guid(index), buffer, static_cast<int>(std::size(buffer))) != 0,
        "Could not read the native playlist GUID");
    std::string guid;
    for (const wchar_t ch : std::wstring_view(buffer)) guid.push_back(static_cast<char>(ch));
    return guid;
}

std::string playlist_name(playlist_manager_v5& host, t_size index) {
    pfc::string8 name;
    expect(host.playlist_get_name(index, name), "Could not read the native playlist name");
    return name.c_str();
}

json local_lists(playlist_manager_v5& host, const json& snapshot = json::object()) {
    const auto cloud = snapshot.value("cloud", std::vector<std::string>{});
    const auto hidden = snapshot.value("hidden", std::vector<std::string>{});
    const auto empty = snapshot.value("empty", std::string{});
    auto result = json::array();
    for (t_size i = 0; i < host.get_playlist_count(); ++i) {
        const auto guid = playlist_guid(host, i);
        if (guid == empty || std::find(cloud.begin(), cloud.end(), guid) != cloud.end() ||
            std::find(hidden.begin(), hidden.end(), guid) != hidden.end()) continue;
        auto tracks = json::array();
        metadb_handle_list items;
        host.playlist_get_all_items(i, items);
        for (const auto& item : items) tracks.push_back(json::array({item->get_path(), item->get_subsong_index()}));
        result.push_back({{"guid", guid}, {"name", playlist_name(host, i)}, {"items", std::move(tracks)}});
    }
    return result;
}

json bridge_snapshot() { return read_json(data_directory() / L"foobox-workspace.json"); }

json run_bridge(json request) {
    static unsigned serial = 0;
    const auto nonce = "native-fixture-" + std::to_string(++serial);
    request["version"] = 1;
    request["nonce"] = nonce;
    write_json(data_directory() / L"foobox-command.json", request);
    expect(mainmenu_commands::g_execute(bridge_command), "Native foobox command was not registered");
    auto snapshot = bridge_snapshot();
    expect(snapshot["nonce"] == nonce, "Native foobox command did not respond");
    if (const auto error = snapshot.value("error", std::string{}); !error.empty()) {
        throw std::runtime_error("Native foobox command failed: " + error);
    }
    return snapshot;
}

void test_initial() {
    auto& client = drive_client();
    client.set_cookie("__pus=SYNTHETIC_FIXTURE");
    const auto files = client.list("0");
    expect(files.size() == 2, "Directory listing failed");
    const auto source = [&](std::string_view id) {
        const auto it = std::find_if(files.begin(), files.end(), [&](const quark::File& file) { return file.id == id; });
        expect(it != files.end(), "Missing fixture file");
        return library::Source{{client.account_id(), it->id, it->name}, "0",
            static_cast<std::int64_t>(it->size), static_cast<std::int64_t>(it->modified)};
    };
    const auto track = source("track");

    auto& db = music_library();
    const auto first = db.create_playlist("Fixture original");
    const auto second = db.create_playlist("Fixture second");
    const auto ids = db.add_tracks(first, {track, track});
    db.move_entry(first, ids[1], 0);
    db.move_playlist(second, 0);
    db.set_tags({track.path.account, track.path.fid, 0}, {"Offline cached title", {}, {}, {}});
    const auto host = playlist_manager::get();
    const auto local_index = host->create_playlist("Isolated local", pfc_infinite, pfc_infinite);
    expect(local_index != pfc_infinite, "Could not create isolated local playlist");
    metadb_handle_ptr local_track;
    const auto native = fixture_path(L"fixture.flac").u8string();
    const auto local_uri = std::string("file://") + reinterpret_cast<const char*>(native.c_str());
    pfc::string8 local_path;
    filesystem::g_get_canonical_path(local_uri.c_str(), local_path);
    input_info_reader::ptr local_reader;
    input_entry::g_open_for_info_read(local_reader, {}, local_path.c_str(), fb2k::noAbort);
    metadb_io::get()->hint_reader(local_reader, local_path.c_str(), fb2k::noAbort);
    metadb::get()->handle_create(local_track, make_playable_location(local_path.c_str(), 0));
    metadb_handle_list local_items;
    local_items.add_item(local_track);
    host->playlist_add_items(local_index, local_items, pfc::bit_array_false());
    host->set_active_playlist(local_index);

    expect(mainmenu_commands::g_execute(show_workspace), "Could not open work area");
    expect(mainmenu_commands::g_execute(show_local), "Could not switch to local music");
    expect(host->get_active_playlist() == local_index, "Work area switch changed active playlist");
    expect(mainmenu_commands::g_execute(show_workspace), "Could not reopen work area");
    expect(host->get_active_playlist() == local_index, "Reopen changed active playlist");
    auto state = db.state();
    state.playlist_id = first;
    state.entry_id = ids[1];
    db.save_state(state);
    test_decode(track);
    test_external_cue(source("sheet"));
    {
        const auto uri = fixture_path(L"local.cue").u8string();
        pfc::string8 canonical;
        const auto local = std::string("file://") + reinterpret_cast<const char*>(uri.c_str());
        filesystem::g_get_canonical_path(local.c_str(), canonical);
        input_info_reader::ptr reader;
        input_entry::g_open_for_info_read(reader, {}, canonical.c_str(), fb2k::noAbort);
        file_info_impl info;
        expect(reader->get_subsong_count() == 2, "Local CUE did not retain both tracks");
        reader->get_info(reader->get_subsong(1), info, fb2k::noAbort);
        const auto title = info.meta_get("title", 0);
        expect(title && std::string_view(title) == "Local second", "Local CUE metadata changed");
    }
    test_identical_source("cbr.mp3", "cbr", 44100);
    test_identical_source("vbr.mp3", "vbr", 44100);
    test_identical_source("hires.wav", "hires", 352800);
    test_identical_source("aac.m4a", "aac", 44100);
    for (const auto mode : {NetworkMode::balanced, NetworkMode::high}) {
        audio_cache().clear();
        music_download().set_mode(mode);
        test_decode(track);
        test_external_cue(source("sheet"));
        test_identical_source("cbr.mp3", "cbr", 44100);
        test_identical_source("vbr.mp3", "vbr", 44100);
        test_identical_source("hires.wav", "hires", 352800);
    }
    music_download().set_mode(NetworkMode::original);
    test_recursive_import();
    test_directory_art(true);
    play_entries(db.playlist_entries(first), 0);
    const auto projected = host->find_playlist("夸克网盘 · 正在播放", pfc_infinite);
    expect(projected != pfc_infinite && host->playlist_get_item_count(projected) == 2, "Host projection failed");
    metadb_handle_ptr previous;
    expect(host->playlist_get_item_handle(previous, local_index, 0) && previous == local_track
        && host->playlist_get_item_count(local_index) == 1, "Cloud playback touched the local playlist");
    playback_control::get()->stop();
    remove_playback_playlist();
    expect(host->find_playlist("夸克网盘 · 正在播放", pfc_infinite) == pfc_infinite, "Could not clean up host projection");
    const auto current = db.find_track(track.path.account, track.path.fid);
    expect(current.has_value(), "Recursive fixture import lost the backing audio");
    metadata::scan_registered(current->source, fb2k::noAbort);
    db.set_tags({track.path.account, track.path.fid, 0}, {"Offline cached title", {}, {}, {}});
    client.clear_cookie();
    expect(db.playlist_entries(first).size() == 2, "Clearing Cookie removed imported tracks");
}

void test_restart() {
    auto& db = music_library();
    expect(!drive_client().has_cookie(), "Test credential survived clear");
    const auto playlists = db.playlists();
    const auto state = db.state();
    expect(playlists.size() == 2 && playlists[0].name == "Fixture second", "Cloud list order did not survive restart");
    expect(state.cloud_workspace && state.playlist_id == playlists[1].id, "Work area selection did not survive");
    const auto entries = db.playlist_entries(state.playlist_id);
    expect(entries.size() == 2 && entries[0].id == state.entry_id
        && entries[0].track.metadata.title == "Offline cached title", "Song order, selection or metadata did not survive");
    const auto cue = db.find_track("default", "sheet");
    expect(cue.has_value(), "CUE source did not survive offline restart");
    const auto scanned = db.scan_snapshot(cue->source);
    expect(scanned && scanned->tracks.size() == 2 &&
        std::abs(scanned->tracks.front().duration - 3.0) < 0.1 && !scanned->tracks.front().info.empty(),
        "Detailed metadata did not survive offline restart");
    expect(db.cover(entries.front().track.source).has_value(), "Embedded art cache did not survive offline restart");
    test_directory_art(false);
    const auto host = playlist_manager_v5::get();
    const auto local_index = host->find_playlist("Isolated local", pfc_infinite);
    expect(local_index != pfc_infinite && host->playlist_get_item_count(local_index) == 1, "Local playlist did not survive");
    expect(mainmenu_commands::g_execute(show_local), "Could not close work area");
    write_json(fixture_path(L"integration-local.json"), local_lists(*host));
}

void test_foobox_projection() {
    auto& db = music_library();
    const auto host = playlist_manager_v5::get();
    const auto locals = read_json(fixture_path(L"integration-local.json"));
    const auto local_index = host->find_playlist("Isolated local", pfc_infinite);
    expect(local_index != pfc_infinite, "Projection did not keep the fixture local list");
    host->set_active_playlist(local_index);
    const auto local_guid = playlist_guid(*host, local_index);
    const auto before = bridge_snapshot();
    expect(before.value("enabled", false) && before.at("cloud").size() == 2 &&
        local_lists(*host, before) == locals, "Initial projection changed the local list inventory");
    const auto archive = host->find_playlist("Fixture second", pfc_infinite);
    const auto music = host->find_playlist("Fixture original", pfc_infinite);
    expect(archive != pfc_infinite && music != pfc_infinite, "Could not find projected music lists");
    const auto archive_guid = playlist_guid(*host, archive);
    const auto music_guid = playlist_guid(*host, music);
    const auto renamed = run_bridge({{"op", "rename"}, {"guid", archive_guid}, {"name", "Fixture archive"}});
    expect(renamed.at("selected") == archive_guid && renamed.at("cloud") == before.at("cloud"),
        "Native rename changed a projected GUID or failed to select the renamed list");
    const auto sorted = run_bridge({{"op", "reorder"}, {"guids", json::array({music_guid, archive_guid})}});
    expect(sorted.at("cloud") == json::array({music_guid, archive_guid}), "Native reorder lost GUIDs or list order");

    const auto updated_music = host->find_playlist("Fixture original", pfc_infinite);
    const auto updated_archive = host->find_playlist("Fixture archive", pfc_infinite);
    expect(updated_music != pfc_infinite && updated_archive != pfc_infinite, "Reordered host list disappeared");
    const auto sheet = db.find_track("default", "sheet");
    expect(sheet.has_value(), "Could not find the saved CUE source");
    const auto uri = media_uri(sheet->source);
    metadb_handle_ptr cue_item;
    metadb::get()->handle_create(cue_item, make_playable_location(uri.c_str(), 2));
    metadb_handle_list added;
    added.add_item(cue_item);
    expect(host->playlist_add_items(updated_music, added, pfc::bit_array_false()),
        "Could not add the fixture subsong to a cloud playlist");
    const t_size order[] = {2, 0, 1};
    expect(host->playlist_reorder_items(updated_music, order, std::size(order)), "Native track reorder was rejected");
    metadb_handle_ptr moved;
    expect(host->playlist_get_item_handle(moved, updated_music, 2), "Could not resolve the track to move");
    metadb_handle_list moved_items;
    moved_items.add_item(moved);
    expect(host->playlist_add_items(updated_archive, moved_items, pfc::bit_array_false()) &&
        host->playlist_remove_items(updated_music, pfc::bit_array_one(2)), "Native cloud transfer was rejected");
    const auto rated = run_bridge({{"op", "rating"}, {"path", uri}, {"subsong", 2}, {"stars", 4}});
    expect(rated.at("cloud") == sorted.at("cloud"), "Track editing changed playlist GUIDs");
    library::Library reopened(data_directory() / L"library.sqlite3");
    const auto projected = reopened.playlist_projection();
    expect(projected.size() == 2 && projected[0].name == "Fixture original" && projected[1].name == "Fixture archive" &&
        projected[0].tracks == std::vector<library::TrackRef>{{"default", "sheet", 2}, {"default", "track", 0}} &&
        projected[1].tracks == std::vector<library::TrackRef>{{"default", "track", 0}},
        "Native track reorder or transfer did not flush to SQLite");
    expect(reopened.rating({"default", "sheet", 2}) == 4 && reopened.rating({"default", "sheet", 0}) == 0,
        "Native rating failed to save to the correct subsong");
    pfc::string8 field;
    expect(cue_item->format_title_legacy(nullptr, field, "%foo_quark_rating%", nullptr) && std::string_view(field.c_str()) == "4",
        "Native titleformat did not expose the persisted rating");
    expect(playlist_guid(*host, host->get_active_playlist()) == local_guid && local_lists(*host, rated) == locals,
        "Native cloud edits changed local playlists or the current local selection");
    write_json(fixture_path(L"integration-projection.json"),
        {{"cloud", rated.at("cloud")}, {"local_selection", local_guid}});
}

metadb_handle_ptr inject_missing_tag() {
    const auto track = music_library().find_track("default", "track");
    expect(track.has_value(), "Could not find the ordinary fixture track");
    const auto uri = media_uri(track->source);
    metadb_handle_ptr item;
    metadb::get()->handle_create(item, make_playable_location(uri.c_str(), 0));
    file_info_impl info;
    expect(item->get_info(info) && info.meta_exists("album"), "Could not find the fixture album tag");
    info.meta_remove_field("album");
    info.meta_set("title", "Native title");
    auto hints = metadb_hint_list_v3::create();
    hints->add_hint_forced(item, info, item->get_filestats(), true);
    hints->on_done();
    return item;
}

void test_foobox_restart() {
    const auto host = playlist_manager_v5::get();
    const auto expected = read_json(fixture_path(L"integration-projection.json"));
    const auto snapshot = bridge_snapshot();
    const auto locals = read_json(fixture_path(L"integration-local.json"));
    expect(snapshot.at("cloud") == expected.at("cloud") && local_lists(*host, snapshot) == locals,
        "Cloud GUIDs, playlist order or local inventory changed across restart");
    expect(playlist_guid(*host, host->get_active_playlist()) == expected.at("local_selection").get<std::string>(),
        "Restart changed local playlist selection");
    const auto music = host->find_playlist("Fixture original", pfc_infinite);
    const auto archive = host->find_playlist("Fixture archive", pfc_infinite);
    expect(music != pfc_infinite && archive != pfc_infinite && host->playlist_get_item_count(music) == 2 &&
        host->playlist_get_item_count(archive) == 1, "Projected native lists did not restore after restart");
    metadb_handle_ptr item;
    expect(host->playlist_get_item_handle(item, music, 0) && item->get_subsong_index() == 2 &&
        music_library().rating({"default", "sheet", 2}) == 4, "Subsong or rating was lost on restart");
    const auto archive_guid = host->playlist_get_guid(archive);
    fixture_append_import(archive_guid, {{"default", "sheet", 1}, {"default", "sheet", 2}});
    const auto verify = host->find_playlist_by_guid(archive_guid);
    metadb_handle_list items;
    host->playlist_get_all_items(verify, items);
    expect(items.size() >= 2 && items[items.size() - 2]->get_subsong_index() == 1 &&
        items[items.size() - 1]->get_subsong_index() == 2,
        "CUE subsongs did not reach the cloud playlist projection");
    for (const auto& list : music_library().playlists()) {
        if (list.name != "Fixture archive") continue;
        const auto saved_items = music_library().playlist_entries(list.id);
        expect(saved_items.size() == items.size() && saved_items.back().subsong == 2 &&
            saved_items[saved_items.size() - 2].subsong == 1, "CUE subsongs were not durably stored");
    }
    const auto saved = music_library().playlist_projection();
    expect(mainmenu_commands::g_execute(detach_bridge) && !bridge_snapshot().value("enabled", true) &&
        local_lists(*host) == locals && music_library().playlist_projection() == saved,
        "Detaching the native workspace affected the local inventory or SQLite playlist data");
}

class IntegrationProbe : public initquit {
public:
    void on_init() override {
        if (!core_api::is_portable_mode_enabled() || !std::filesystem::is_regular_file(fixture_path(L"fixture-enable"))) return;
        if (std::filesystem::is_regular_file(fixture_path(L"fixture-browser"))) {
            drive_client().set_cookie("__pus=SYNTHETIC_FIXTURE");
            std::ifstream mode_file(fixture_path(L"fixture-network-mode"));
            unsigned mode = 0;
            if (mode_file >> mode && mode <= 2)
                fb2k::inMainThread([mode] { music_download().set_mode(static_cast<NetworkMode>(mode)); });
            return;
        }
        fb2k::inMainThread([] { fb2k::inMainThread(run); });
    }

private:
    static void run() {
        std::string result;
        try {
            std::ifstream stage_file(fixture_path(L"integration-stage.txt"));
            int stage = -1;
            stage_file >> stage;
            switch (stage) {
            case 0:
                test_initial();
                result = "PASS cloud listing, workspace switching, FLAC tags/cover/seek, CBR/VBR MP3 and M4A/AAC, 352800 Hz PCM, recursive CUE import, signing renewal; native decode and seek exercised in all network modes";
                break;
            case 1:
                test_restart();
                result = "PASS restart, offline metadata, cloud order and selection, local list retained";
                break;
            case 2: {
                test_foobox_projection();
                const auto item = inject_missing_tag();
                fb2k::inMainThread([item] {
                    std::ofstream marker(fixture_path(L"integration-result.txt"), std::ios::binary);
                    pfc::string8 tags;
                    if (item->format_title_legacy(nullptr, tags, "$meta(title)|$meta(album)", nullptr) &&
                        std::string_view(tags.c_str()) == "Native title|BackingAlbum") {
                        marker << "PASS foobox projection, native edits, rating and ordinary tag repair\n";
                    } else {
                        marker << "FAIL ordinary tags were not restored through metadb\n";
                    }
                });
                return;
            }
            case 3:
                test_foobox_restart();
                result = "PASS foobox restart, stable GUIDs, native list edits and rating, safe detach";
                break;
            default:
                throw std::runtime_error("Unknown integration test stage");
            }
        } catch (const std::exception& error) {
            result = std::string("FAIL ") + error.what();
        }
        std::ofstream(fixture_path(L"integration-result.txt"), std::ios::binary) << result << '\n';
    }
};

static initquit_factory_t<IntegrationProbe> integration_probe;

}  // namespace

std::unique_ptr<quark::Client> fixture_client(const std::filesystem::path& path) {
    if (!core_api::is_portable_mode_enabled() || !std::filesystem::is_regular_file(fixture_path(L"fixture-enable"))) {
        throw std::runtime_error("Integration fixture requires an isolated portable profile");
    }
    return ClientTestAccess::make(path, std::make_unique<FixtureTransport>(fixture_path(L"fixture.flac")));
}

}  // namespace foo_quark
