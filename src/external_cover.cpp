#include "external_cover.h"
#include "audio_cache.h"
#include "library/artwork.h"
#include "cue_text.h"

#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <fstream>
#include <map>
#include <mutex>
#include <unordered_set>

namespace foo_quark::artwork {
namespace {

constexpr size_t max_image = 8 * 1024 * 1024;
std::timed_mutex art_transfer;
std::atomic_uint foreground_requests{};

auto& cache() {
    static library::ArtworkCache store(data_directory() / L"artwork.sqlite3");
    return store;
}

std::wstring folded(std::string_view name) {
    return pfc::stringcvt::string_wide_from_utf8(pfc::string8(name.data(), name.size())).get_ptr();
}

bool equal(std::string_view a, std::string_view b) {
    if (a.empty() || b.empty()) return a.empty() && b.empty();
    const auto x = folded(a), y = folded(b);
    return CompareStringOrdinal(x.data(), static_cast<int>(x.size()), y.data(), static_cast<int>(y.size()), TRUE)
        == CSTR_EQUAL;
}

std::string_view stem(std::string_view name) {
    return name.substr(0, name.rfind('.'));
}

struct Request {
    library::ArtKey key;
    library::Source source;
    std::vector<library::Source> backing;
    std::string album;
};

std::optional<Request> make_request(const library::TrackPath& path, const char* album) {
    const auto track = music_library().find_track(path.account, path.fid);
    if (!track) return {};
    auto backing = cue::is_cue_filename(track->source.path.name) ?
        music_library().cue_dependencies(track->source) : std::vector<library::Source>{};
    const auto& dir = backing.empty() ? track->source.parent : backing.front().parent;
    if (!quark::valid_id(dir)) return {};
    auto name = album && *album ? std::string(album) : track->metadata.album;
    if (name.empty() && !backing.empty()) {
        const auto saved = music_library().scan_snapshot(track->source);
        if (saved && !saved->tracks.empty()) {
            for (const auto& field : saved->tracks.front().tags)
                if (_stricmp(field.name.c_str(), "album") == 0 && !field.values.empty()) name = field.values.front();
        }
    }
    // Real album tags share a lookup. Untagged tracks can still match a sidecar
    // named like their source without binding an unrelated album in that folder.
    auto key = name.empty() ? "file:" + track->source.path.fid : "album:" + name;
    return Request{{path.account, dir, std::move(key)}, track->source, std::move(backing), std::move(name)};
}

int cover_rank(const quark::File& file, const Request& request) {
    if (file.folder || file.size < 8 || file.size > max_image || file.modified > INT64_MAX) return 0;
    const auto name = std::string_view(file.name);
    const auto ext = name.rfind('.');
    if (ext == name.npos || (!equal(name.substr(ext), ".jpg") && !equal(name.substr(ext), ".jpeg")
        && !equal(name.substr(ext), ".png"))) return 0;
    const auto label = name.substr(0, ext);
    if (equal(label, "封面") || equal(label, "正面") || equal(label, "cover") || equal(label, "front")) return 4;
    if (equal(label, request.album) || equal(label, stem(request.source.path.name)) ||
        std::any_of(request.backing.begin(), request.backing.end(),
            [&](const auto& source) { return equal(label, stem(source.path.name)); })) return 5;
    if (equal(label, "folder") || equal(label, "album")) return 3;
    return 0;
}

bool disc_name(std::string_view name) {
    while (!name.empty() && name.front() == ' ') name.remove_prefix(1);
    size_t prefix = 0;
    if (name.size() >= 2 && equal(name.substr(0, 2), "cd")) prefix = 2;
    else if (name.size() >= 4 && (equal(name.substr(0, 4), "disc") || equal(name.substr(0, 4), "disk"))) prefix = 4;
    if (!prefix) return false;
    name.remove_prefix(prefix);
    const auto start = name.find_first_not_of(" -_");
    if (start == name.npos) return false;
    name.remove_prefix(start);
    return name.size() <= 2 && name.find_first_not_of("0123456789") == name.npos;
}

bool prepare_image(std::vector<std::uint8_t>& bytes) {
    using Microsoft::WRL::ComPtr;
    const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct Scope { HRESULT status; ~Scope() { if (SUCCEEDED(status)) CoUninitialize(); } } scope{com};
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) return false;
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) return false;
    ComPtr<IWICStream> stream;
    if (FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(bytes.data(), static_cast<DWORD>(bytes.size())))) return false;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder))) return false;
    GUID container{};
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT width{}, height{};
    if (FAILED(decoder->GetContainerFormat(&container)) ||
        (container != GUID_ContainerFormatPng && container != GUID_ContainerFormatJpeg) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) ||
        !width || !height || width > 4096 || height > 4096) return false;
    if (bytes.size() <= 96 * 1024 && (std::max)(width, height) <= 1024) return true;

    const auto edge = (std::max)(width, height);
    if (edge > 768) {
        width = (std::max)(1u, width * 768 / edge);
        height = (std::max)(1u, height * 768 / edge);
    }
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(frame.Get(), width, height, WICBitmapInterpolationModeFant)) ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat24bppBGR,
            WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    ComPtr<IStream> output;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> encoded;
    ComPtr<IPropertyBag2> props;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &output)) ||
        FAILED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(output.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&encoded, &props))) return false;
    PROPBAG2 setting{};
    wchar_t name[] = L"ImageQuality";
    setting.pstrName = name;
    VARIANT quality{};
    quality.vt = VT_R4;
    quality.fltVal = 0.82f;
    auto pixel_format = GUID_WICPixelFormat24bppBGR;
    if (FAILED(props->Write(1, &setting, &quality)) || FAILED(encoded->Initialize(props.Get())) ||
        FAILED(encoded->SetSize(width, height)) || FAILED(encoded->SetPixelFormat(&pixel_format)) ||
        FAILED(encoded->WriteSource(converter.Get(), nullptr)) || FAILED(encoded->Commit()) ||
        FAILED(encoder->Commit())) return false;
    STATSTG stats{};
    HGLOBAL buffer{};
    if (FAILED(output->Stat(&stats, STATFLAG_NONAME)) || stats.cbSize.QuadPart > max_image ||
        FAILED(GetHGlobalFromStream(output.Get(), &buffer))) return false;
    const auto* data = static_cast<const std::uint8_t*>(GlobalLock(buffer));
    if (!data) return false;
    struct Release { HGLOBAL handle; ~Release() { GlobalUnlock(handle); } } release{buffer};
    bytes.assign(data, data + static_cast<size_t>(stats.cbSize.QuadPart));
    return !bytes.empty();
}

using Listings = std::map<std::string, std::vector<quark::File>>;

std::vector<std::uint8_t> resolve(const Request& request, abort_callback& abort, bool refresh,
    bool background, Listings* batch = nullptr) {
    abort.check();
    auto saved = cache().find(request.key);
    if ((!refresh && saved.fresh) || core_api::is_main_thread()) return saved.bytes;
    if (!drive_client().has_cookie() || request.key.account != drive_client().account_id()) return saved.bytes;
    struct Demand {
        bool foreground;
        explicit Demand(bool active) : foreground(active) { if (foreground) ++foreground_requests; }
        ~Demand() { if (foreground) --foreground_requests; }
    } demand(!background);
    std::unique_lock lock(art_transfer, std::defer_lock);
    while (true) {
        abort.check();
        if (background && foreground_requests.load()) { abort.sleep(0.03); continue; }
        if (lock.try_lock_for(std::chrono::milliseconds(40))) break;
    }
    if (!refresh) {
        saved = cache().find(request.key);
        if (saved.fresh) return saved.bytes;
    }
    const auto cancel = [&] { return abort.is_aborting(); };
    while (audio_cache().foreground_busy()) abort.sleep(0.025);
    Listings temporary;
    auto& listings = batch ? *batch : temporary;
    const auto listing = [&](const std::string& id) -> const std::vector<quark::File>& {
        if (const auto hit = listings.find(id); hit != listings.end()) return hit->second;
        auto files = drive_client().list(id, cancel);
        observe_folders(id, files);
        if (listings.size() >= 64) listings.erase(listings.begin());
        return listings.emplace(id, std::move(files)).first->second;
    };
    const auto from_directory = [&](const auto& files, bool parent) -> std::vector<std::uint8_t> {
        std::vector<std::pair<int, const quark::File*>> choices;
        for (const auto& file : files) {
            const auto rank = cover_rank(file, request);
            if (rank) choices.emplace_back(rank, &file);
        }
        std::stable_sort(choices.begin(), choices.end(), [](auto a, auto b) { return a.first > b.first; });
        for (const auto& [rank, file] : choices) {
            abort.check();
            if (parent && rank == 5 && !equal(stem(file->name), request.album)) continue;
            const library::ArtFile image{file->id, static_cast<library::Id>(file->size), static_cast<library::Id>(file->modified)};
            auto bytes = refresh ? std::vector<std::uint8_t>{} : cache().find_image(request.key.account, image);
            if (bytes.empty()) {
                auto reader = drive_client().open({file->id, file->size, file->modified});
                bytes.resize(static_cast<size_t>(file->size));
                for (size_t offset = 0; offset < bytes.size();) {
                    while (audio_cache().foreground_busy()) abort.sleep(0.025);
                    const auto count = (std::min)(AudioCache::block_bytes, bytes.size() - offset);
                    if (reader->read_at(offset, bytes.data() + offset, count, cancel) != count)
                        throw exception_io_data("封面读取不完整。");
                    offset += count;
                }
                if (!prepare_image(bytes)) continue;
                reader->check_active(cancel);
            }
            cache().save(request.key, image, bytes);
            return bytes;
        }
        return {};
    };
    auto bytes = from_directory(listing(request.key.directory), false);
    if (!bytes.empty()) return bytes;
    if (const auto child = cache().folder(request.key.account, request.key.directory);
        child && disc_name(child->name) && child->parent != "0" && child->parent != child->id) {
        const auto& files = listing(child->parent);
        if (std::any_of(files.begin(), files.end(), [&](const auto& file) {
                return file.folder && file.id == child->id && disc_name(file.name);
            })) {
            bytes = from_directory(files, true);
            if (!bytes.empty()) return bytes;
        }
    }
    cache().save(request.key, {}, {});
    return {};
}

} // namespace

std::string album_directory(std::string_view account, std::string_view directory) {
    try {
        auto folder = cache().folder(account, directory);
        if (!folder) return {};
        if (disc_name(folder->name)) {
            if (auto parent = cache().folder(account, folder->parent)) return parent->name;
            return {};
        }
        return folder->name;
    } catch (const std::exception&) {
        return {};
    }
}

void observe_folders(std::string_view parent, const std::vector<quark::File>& files) {
    std::vector<library::ArtFolder> folders;
    for (const auto& item : files) if (item.folder) folders.push_back({item.id, item.name, {}});
    if (folders.empty()) return;
    try { cache().observe(drive_client().account_id(), parent, folders); }
    catch (const std::exception&) {}
}

std::vector<std::uint8_t> front(const library::TrackPath& path, const char* album, abort_callback& abort) {
    const auto request = make_request(path, album);
    if (!request) return {};
    try { return resolve(*request, abort, false, false); }
    catch (const exception_aborted&) { throw; }
    catch (const std::exception&) {
        try { return cache().find(request->key).bytes; }
        catch (const std::exception&) { return {}; }
    }
}

void scan_playlist(t_size playlist, bool refresh, metadb_handle_list_cref selected) {
    metadb_handle_list items;
    if (refresh) items.add_items(selected);
    else {
        metadb_handle_ptr playing;
        if (playback_control::get()->get_now_playing(playing)) items.add_item(playing);
        items.add_items(selected);
        metadb_handle_list all;
        playlist_manager::get()->playlist_get_all_items(playlist, all);
        items.add_items(all);
    }
    auto notified = std::make_shared<metadb_handle_list>(items);
    auto counts = std::make_shared<std::array<size_t, 3>>();
    auto job = threaded_process_callback_lambda::create({},
        [items = std::move(items), counts, refresh](threaded_process_status& status, abort_callback& abort) {
            Listings listings;
            std::unordered_set<std::string> done;
            std::unordered_set<std::string> sources;
            size_t index = 0;
            for (const auto& item : items) {
                status.set_progress(++index, items.size());
                abort.check();
                const auto path = library::parse_track_uri(item->get_path());
                if (!path || !sources.insert(path->account + '/' + path->fid).second) continue;
                file_info_impl info;
                item->get_info(info);
                try {
                    const auto request = make_request(*path, info.meta_get("album", 0));
                    if (!request || !done.insert(request->key.account + '/' + request->key.directory + '/'
                        + request->key.album).second) continue;
                    status.set_item(request->source.path.name.c_str());
                    const bool found = !resolve(*request, abort, refresh, true, &listings).empty();
                    ++(*counts)[found ? 0 : 1];
                } catch (const exception_aborted&) { throw; }
                catch (const quark::Error& e) {
                    ++(*counts)[2];
                    if (e.kind() == quark::ErrorKind::login || e.kind() == quark::ErrorKind::credential ||
                        e.kind() == quark::ErrorKind::rate) break;
                } catch (const std::exception&) { ++(*counts)[2]; }
            }
        }, [counts, notified](auto, bool aborted) {
            std::ofstream(data_directory() / L"artwork-scan.txt", std::ios::trunc)
                << (*counts)[0] << ' ' << (*counts)[1] << ' ' << (*counts)[2] << ' ' << aborted;
            if (notified->size()) {
                const auto revision = std::chrono::steady_clock::now().time_since_epoch().count();
                std::ofstream(data_directory() / L"artwork-revision.txt", std::ios::trunc) << revision;
                metadb_io::get()->dispatch_refresh(*notified);
            }
            const auto summary = std::string(aborted ? "扫描已停止。\n" : "") + "可用封面 " +
                std::to_string((*counts)[0]) + " 项，未找到 " + std::to_string((*counts)[1]) +
                " 项，读取失败 " + std::to_string((*counts)[2]) + " 项。";
            popup_message::g_show(summary.c_str(), "夸克专辑封面");
        });
    threaded_process::g_run_modeless(job, threaded_process::flag_show_abort |
        threaded_process::flag_show_progress | threaded_process::flag_show_item |
        threaded_process::flag_show_delayed, core_api::get_main_window(), "读取夸克网盘封面");
}

} // namespace foo_quark::artwork
