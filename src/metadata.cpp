#include "metadata.h"
#include "catalog_repair.h"

#include <cmath>
#include <unordered_set>

namespace foo_quark::metadata {
namespace {

constexpr std::size_t max_tag_size = 16 * 1024;
constexpr std::size_t max_cover_size = 8 * 1024 * 1024;
constexpr std::uint32_t max_subsongs = 4096;

std::string tag(const file_info& info, const char* name, bool multi_value = false) {
    std::string result;
    for (std::size_t i = 0;; ++i) {
        const auto* value = info.meta_get(name, i);
        if (!value) break;
        const std::string_view part(value);
        const auto separator = result.empty() || part.empty() ? 0u : 2u;
        if (part.size() + separator > max_tag_size - result.size()) break;
        if (separator) result += "; ";
        result += part;
        if (!multi_value || i == 127) break;
    }
    return result;
}

} // namespace

void restore_info(const library::ScannedTrack& track, file_info& info) {
    info.reset();
    info.set_length(track.duration);
    for (const auto& field : track.tags) {
        for (const auto& value : field.values) {
            if (!info.info_set_replaygain(field.name.c_str(), value.c_str()))
                info.meta_add(field.name.c_str(), value.c_str());
        }
    }
    for (const auto& field : track.info) info.info_set(field.name.c_str(), field.values.front().c_str());
}

bool merge_saved_tags(const library::ScannedTrack& track, file_info& info, bool cue) {
    bool changed = cue && info.info_remove("referenced_file");
    for (const auto& field : track.tags) {
        const auto* name = field.name.c_str();
        if (field.values.empty() || field.values.front().empty()) continue;
        const auto before = info.meta_get(name, 0);
        const bool title = _stricmp(name, "title") == 0;
        const bool placeholder = title && before && (_stricmp(before, "audio") == 0 ||
            _stricmp(before, "audio.qcue") == 0 || _stricmp(before, "audio.cue") == 0);
        // External CUE tags are scoped to the selected subsong, independent
        // of the backing audio's tags. Preserve the native technical fields.
        const bool damaged = catalog_field(name) && before && damaged_catalog_value(before) &&
            !damaged_catalog_value(field.values.front());
        if (!cue && before && *before && !placeholder && !damaged) continue;
        if (replaygain_info::g_is_meta_replaygain(name)) continue;
        const auto index = info.meta_find(name);
        if (index != pfc_infinite && info.meta_enum_value_count(index) == field.values.size()) {
            bool same = true;
            for (t_size i = 0; i < field.values.size(); ++i)
                if (info.meta_enum_value(index, i) != field.values[i]) { same = false; break; }
            if (same) continue;
        }
        info.meta_remove_field(name);
        for (const auto& value : field.values) info.meta_add(name, value.c_str());
        changed = true;
    }
    if (track.duration > 0 && (info.get_length() <= 0 ||
            (cue && std::abs(info.get_length() - track.duration) > 0.000001))) {
        info.set_length(track.duration);
        changed = true;
    }
    return changed;
}

std::vector<Subsong> scan(const library::Source& source, abort_callback& abort,
    const std::function<bool(std::vector<library::ScannedTrack>&)>& save) {
    abort.check();
    const auto uri = media_uri(source);
    auto decode_uri = uri;
    // Explicit scans read the CUE itself so a refresh can replace older snapshots.
    if (decode_uri.ends_with(".qcue")) decode_uri.replace(decode_uri.size() - 5, 5, ".cue");
    file_ptr file;
    filesystem::g_open_read(file, uri.c_str(), abort);
    input_info_reader::ptr reader;
    input_entry::g_open_for_info_read(reader, std::move(file), decode_uri.c_str(), abort);
    const auto count = reader->get_subsong_count();
    if (count == 0 || count > max_subsongs) throw exception_io_data("源文件返回了无效的分轨数量。");

    std::vector<Subsong> result;
    std::vector<library::ScannedTrack> details;
    result.reserve(count);
    details.reserve(count);
    std::unordered_set<std::uint32_t> seen;
    const auto stats = uri == decode_uri ? reader->get_file_stats(abort)
        : filesystem::g_get_stats2(uri.c_str(), stats2_legacy, abort).to_legacy();
    std::size_t stored_bytes = 0;
    for (std::uint32_t ordinal = 0; ordinal < count; ++ordinal) {
        abort.check();
        const auto index = reader->get_subsong(ordinal);
        if (!seen.insert(index).second) throw exception_io_data("源文件返回了重复的分轨编号。");
        file_info_impl info;
        reader->get_info(index, info, abort);
        library::ScannedTrack track{index, info.get_length()};
        for (t_size field = 0; field < info.meta_get_count(); ++field) {
            auto& tag = track.tags.emplace_back(library::MetadataField{info.meta_enum_name(field), {}});
            for (t_size v = 0; v < info.meta_enum_value_count(field); ++v) {
                tag.values.emplace_back(info.meta_enum_value(field, v));
                stored_bytes += tag.name.size() + tag.values.back().size() + 8;
            }
        }
        for (t_size field = 0; field < info.info_get_count(); ++field) {
            const auto& entry = track.info.emplace_back(library::MetadataField{
                info.info_enum_name(field), {info.info_enum_value(field)}});
            stored_bytes += entry.name.size() + entry.values.front().size() + 8;
        }
        const auto rg = info.get_replaygain();
        if (rg.is_track_gain_present()) track.tags.push_back({"replaygain_track_gain", {format_rg_gain(rg.m_track_gain).c_str()}});
        if (rg.is_album_gain_present()) track.tags.push_back({"replaygain_album_gain", {format_rg_gain(rg.m_album_gain).c_str()}});
        if (rg.is_track_peak_present()) track.tags.push_back({"replaygain_track_peak", {format_rg_peak(rg.m_track_peak).c_str()}});
        if (rg.is_album_peak_present()) track.tags.push_back({"replaygain_album_peak", {format_rg_peak(rg.m_album_peak).c_str()}});
        if (stored_bytes > 2 * 1024 * 1024) throw exception_io_data("音乐扫描记录超过 2 MiB。");
        details.push_back(std::move(track));
        result.push_back({index, {tag(info, "title"), tag(info, "artist", true), tag(info, "album"), {}}});
    }
    if (save && !save(details)) throw exception_io_data("音乐文件在扫描期间更新，请重试。");
    for (const auto& track : details) {
        metadb_handle_ptr handle;
        metadb::get()->handle_create(handle, make_playable_location(uri.c_str(), track.subsong));
        file_info_impl info;
        restore_info(track, info);
        if (uri.ends_with(".qcue")) info.info_remove("referenced_file");
        metadb_io::get()->hint_async(handle, info, stats, true);
    }
    return result;
}

std::vector<std::uint8_t> front_cover(const library::Source& source, abort_callback& abort) {
    abort.check();
    const auto uri = media_uri(source);
    file_ptr file;
    filesystem::g_open_read(file, uri.c_str(), abort);
    try {
        auto extractor = album_art_extractor::g_open(std::move(file), uri.c_str(), abort);
        const auto image = extractor->query(album_art_ids::cover_front, abort);
        abort.check();
        if (!image.is_valid() || image->size() == 0 || image->size() > max_cover_size) return {};
        const auto* begin = static_cast<const std::uint8_t*>(image->data());
        return {begin, begin + image->size()};
    } catch (const exception_album_art_not_found&) {
        return {};
    } catch (const exception_album_art_unsupported_format&) {
        return {};
    } catch (const exception_io_unsupported_format&) {
        return {};
    }
}

} // namespace foo_quark::metadata
