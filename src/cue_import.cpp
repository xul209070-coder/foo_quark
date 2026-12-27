#include "cue_text.h"
#include "metadata.h"

#include <limits>

namespace foo_quark::metadata {

std::optional<library::CueSheet> prepare_cue(const library::Source& source, abort_callback& abort) {
    if (!cue::is_cue_filename(source.path.name)) return std::nullopt;
    return prepare_cue(source, abort, drive_client().list(source.parent, [&] { return abort.is_aborting(); }));
}

std::optional<library::CueSheet> prepare_cue(const library::Source& source, abort_callback& abort,
    const std::vector<quark::File>& directory, bool relink_same_basename) {
    if (!cue::is_cue_filename(source.path.name)) return std::nullopt;
    if (source.size <= 0 || static_cast<std::uint64_t>(source.size) > cue::max_bytes || source.modified < 0) {
        throw std::invalid_argument("CUE 文件为空、超过 256 KiB，或文件信息无效。");
    }
    auto& client = drive_client();
    if (source.path.account != client.account_id()) throw std::invalid_argument("CUE 不属于当前夸克凭证槽。");
    auto reader = client.open({source.path.fid, static_cast<std::uint64_t>(source.size),
        static_cast<std::uint64_t>(source.modified)});
    const auto cancel = [&abort] { return abort.is_aborting(); };
    std::string bytes(static_cast<std::size_t>(source.size), '\0');
    const auto read = reader->read_at(0, bytes.data(), bytes.size(), cancel);
    if (read != bytes.size()) throw exception_io_data("CUE 文件未能完整读取。");

    const auto max_integer = static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)());
    std::vector<library::Source> siblings;
    for (const auto& file : directory) {
        if (file.folder || !file.size || file.size > max_integer || file.modified > max_integer ||
            !library::is_music_filename(file.name) || library::is_iso_filename(file.name)) continue;
        siblings.push_back({{source.path.account, file.id, file.name}, source.parent,
            static_cast<std::int64_t>(file.size), static_cast<std::int64_t>(file.modified)});
    }
    auto parsed = cue::sanitize(bytes, source, siblings, relink_same_basename);
    reader->check_active(cancel);
    library::CueSheet result{source, std::move(parsed.text), {}};
    result.targets.reserve(parsed.files.size());
    for (auto& item : parsed.files) result.targets.push_back({std::move(item.alias), std::move(item.source)});
    return result;
}

} // namespace foo_quark::metadata
