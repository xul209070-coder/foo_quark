#include "catalog_repair.h"

#include <algorithm>
#include <charconv>
#include <cstring>

namespace foo_quark::metadata {
namespace {

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t");
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

bool equal(std::string_view a, std::string_view b) {
    return a.size() == b.size() && (a.empty() || _strnicmp(a.data(), b.data(), a.size()) == 0);
}

bool ordinal(std::string_view number) {
    unsigned value{};
    const auto end = number.data() + number.size();
    const auto converted = std::from_chars(number.data(), end, value);
    return converted.ec == std::errc{} && converted.ptr == end && value > 0;
}

} // namespace

bool damaged_catalog_value(std::string_view value) {
    value = trim(value);
    return value.find("??") != value.npos || value.find("\xef\xbf\xbd") != value.npos ||
        (!value.empty() && value.find_first_not_of("?") == value.npos);
}

bool catalog_field(std::string_view field) {
    return equal(field, "title") || equal(field, "artist") || equal(field, "album") ||
        equal(field, "album artist") || equal(field, "albumartist");
}

bool repair_catalog_tags(library::ScannedTrack& song, std::string_view filename, std::string_view album_folder) {
    auto stem = filename.substr(0, filename.rfind('.'));
    if (!stem.starts_with('(')) return false;
    const auto number_end = stem.find(')');
    if (number_end == stem.npos || !ordinal(stem.substr(1, number_end - 1))) return false;
    stem = trim(stem.substr(number_end + 1));
    if (!stem.starts_with('[')) return false;
    const auto artist_end = stem.find(']');
    if (artist_end == stem.npos) return false;
    const auto artist = trim(stem.substr(1, artist_end - 1));
    const auto title = trim(stem.substr(artist_end + 1));
    auto album = trim(album_folder);
    std::string formatted_album;
    const auto open = album.find("《");
    const auto close = album.find("》");
    if (open != album.npos && close != album.npos && close > open) {
        const auto suffix = trim(album.substr(close + std::string_view("》").size()));
        album.remove_prefix(open + std::string_view("《").size());
        album = trim(album);
        formatted_album = album.substr(0, album.find("》"));
        if (const auto last = suffix.find("]"); suffix.starts_with('[') && last != suffix.npos) {
            formatted_album += ' ';
            formatted_album += suffix.substr(0, last + 1);
        }
        album = formatted_album;
    }
    bool changed = false;
    bool found_artist = false;
    for (auto& field : song.tags) {
        const auto replacement = equal(field.name, "title") ? title : equal(field.name, "artist") ? artist
            : equal(field.name, "album") ? album : std::string_view{};
        if (equal(field.name, "artist")) {
            found_artist = true;
            if (field.values.empty()) {
                field.values.push_back(std::string(artist));
                changed = changed || !artist.empty();
            }
        }
        if (replacement.empty() || damaged_catalog_value(replacement)) continue;
        for (auto& value : field.values) if (damaged_catalog_value(value)) {
            value = replacement;
            changed = true;
        }
    }
    if (!found_artist && !artist.empty()) {
        song.tags.push_back({"artist", {std::string(artist)}});
        changed = true;
    }
    return changed;
}

} // namespace foo_quark::metadata
