#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "cue_text.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <stdexcept>
#include <unordered_set>

namespace foo_quark::cue {
namespace {

constexpr UINT gb18030 = 54936;
constexpr unsigned max_track = 99;

std::string upper_ascii(std::string_view value) {
    std::string result(value);
    for (auto& ch : result) if (ch >= 'a' && ch <= 'z') ch -= 'a' - 'A';
    return result;
}

std::string lower_extension(std::string_view name) {
    const auto dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0) return {};
    std::string result(name.substr(dot));
    for (auto& ch : result) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    return result;
}

std::wstring to_wide(std::string_view bytes, UINT codepage) {
    if (bytes.empty()) return {};
    const auto length = MultiByteToWideChar(codepage, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (!length) return {};
    std::wstring text(length, L'\0');
    MultiByteToWideChar(codepage, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), text.data(), length);
    return text;
}

std::wstring composed(std::string_view value) {
    const auto wide = to_wide(value, CP_UTF8);
    if (wide.empty()) return {};
    const auto length = NormalizeString(NormalizationC, wide.data(), static_cast<int>(wide.size()), nullptr, 0);
    if (length <= 0) return wide;
    std::wstring result(length, L'\0');
    const auto written = NormalizeString(NormalizationC, wide.data(), static_cast<int>(wide.size()), result.data(), length);
    if (written <= 0) return wide;
    result.resize(written);
    return result;
}

std::string decode(std::string_view bytes) {
    if (bytes.empty() || bytes.size() > max_bytes) throw std::invalid_argument("CUE 文件为空或超过 256 KiB。");
    std::wstring text;
    if (bytes.starts_with("\xff\xfe") || bytes.starts_with("\xfe\xff")) {
        const bool little = bytes.starts_with("\xff\xfe");
        bytes.remove_prefix(2);
        if (bytes.size() % 2) throw std::invalid_argument("CUE 的 UTF-16 编码无效。");
        text.reserve(bytes.size() / 2);
        for (std::size_t i = 0; i < bytes.size(); i += 2) {
            const auto lo = static_cast<unsigned char>(bytes[i + (little ? 0 : 1)]);
            const auto hi = static_cast<unsigned char>(bytes[i + (little ? 1 : 0)]);
            text.push_back(static_cast<wchar_t>(lo | (hi << 8)));
        }
    } else {
        const bool marked = bytes.starts_with("\xef\xbb\xbf");
        if (marked) bytes.remove_prefix(3);
        text = to_wide(bytes, CP_UTF8);
        if (text.empty() && !marked) text = to_wide(bytes, gb18030);
    }
    if (text.empty()) throw std::invalid_argument("无法识别 CUE 的 UTF-8、UTF-16 或 GB18030 编码。");
    for (const auto ch : text) {
        if ((ch < L' ' && ch != L'\t' && ch != L'\r' && ch != L'\n') || (ch >= 0x7f && ch <= 0x9f) ||
            ch == 0x2028 || ch == 0x2029 || ch == 0xfeff) {
            throw std::invalid_argument("CUE 含有不支持的控制字符。");
        }
    }
    const auto length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (!length || static_cast<std::size_t>(length) > max_bytes) throw std::invalid_argument("CUE 编码无效或文本超过 256 KiB。");
    std::string output(length, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), output.data(), length, nullptr, nullptr);
    return output;
}

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t");
    if (first == std::string_view::npos) return {};
    return value.substr(first, value.find_last_not_of(" \t") - first + 1);
}

std::string_view take_word(std::string_view& rest) {
    const auto end = rest.find_first_of(" \t");
    const auto word = rest.substr(0, end);
    rest = end == std::string_view::npos ? std::string_view{} : trim(rest.substr(end));
    return word;
}

std::optional<unsigned> number(std::string_view text) {
    if (text.empty() || text.size() > 5) return std::nullopt;
    unsigned value = 0;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ec == std::errc{} && parsed.ptr == end) return value;
    return std::nullopt;
}

bool valid_time(std::string_view value) {
    const auto minute = number(value.substr(0, value.find(':')));
    const auto first = value.find(':'), last = value.rfind(':');
    if (!minute || first == last) return false;
    const auto second = number(value.substr(first + 1, last - first - 1));
    const auto frame = number(value.substr(last + 1));
    return second && *second < 60 && frame && *frame < 75;
}

bool plain_name(std::string_view name) {
    return !name.empty() && name.size() <= 2048 && name != "." && name != ".." &&
        name.find_first_of("/\\:\"<>|?*\t") == std::string_view::npos;
}

std::string_view file_argument(std::string_view& args) {
    if (!args.starts_with('"')) return take_word(args);
    args.remove_prefix(1);
    const auto close = args.find('"');
    if (close == std::string_view::npos || close + 1 == args.size() || (args[close + 1] != ' ' && args[close + 1] != '\t')) {
        throw std::invalid_argument("CUE 的 FILE 文件名缺少结束引号或类型。");
    }
    const auto name = args.substr(0, close);
    args = trim(args.substr(close + 1));
    return name;
}

const library::Source& match_file(std::string_view filename, const library::Source& cue_source,
                                  const std::vector<library::Source>& siblings, bool relink) {
    const library::Source* exact = nullptr;
    const library::Source* folded = nullptr;
    bool ambiguous = false;
    const auto requested = composed(filename);
    const auto alternate = relink ? composed(std::string(cue_source.path.name.substr(0,
        cue_source.path.name.rfind('.'))) + lower_extension(filename)) : std::wstring{};
    const library::Source* same_basename = nullptr;
    bool basename_ambiguous = false;
    for (const auto& item : siblings) {
        if (item.path.account != cue_source.path.account || item.parent != cue_source.parent ||
            item.path.fid == cue_source.path.fid || item.size <= 0 || item.modified < 0 ||
            !library::is_music_filename(item.path.name) || is_cue_filename(item.path.name)) continue;
        if (item.path.name == filename) {
            if (exact && exact->path.fid != item.path.fid) throw std::invalid_argument("CUE 引用的同目录音频文件名有重名。");
            exact = &item;
        }
        if (!exact) {
            const auto candidate = composed(item.path.name);
            if (CompareStringOrdinal(requested.data(), static_cast<int>(requested.size()), candidate.data(),
                                     static_cast<int>(candidate.size()), TRUE) == CSTR_EQUAL) {
                if (folded && folded->path.fid != item.path.fid) ambiguous = true;
                folded = &item;
            }
            if (!alternate.empty() && CompareStringOrdinal(alternate.data(), static_cast<int>(alternate.size()),
                    candidate.data(), static_cast<int>(candidate.size()), TRUE) == CSTR_EQUAL) {
                if (same_basename && same_basename->path.fid != item.path.fid) basename_ambiguous = true;
                same_basename = &item;
            }
        }
    }
    if (exact) return *exact;
    if (ambiguous) throw std::invalid_argument("CUE 音频文件名按大小写匹配时有多个同目录候选项。");
    if (!folded && same_basename && !basename_ambiguous) return *same_basename;
    if (!folded) throw std::invalid_argument("CUE 引用的音频文件在同一夸克目录中找不到。");
    return *folded;
}

bool harmless(std::string_view command) {
    constexpr std::array<std::string_view, 8> allowed{
        "TITLE", "PERFORMER", "SONGWRITER", "CATALOG", "ISRC", "FLAGS", "REM", "PREGAP"
    };
    return std::find(allowed.begin(), allowed.end(), command) != allowed.end();
}

} // namespace

bool is_cue_filename(std::string_view filename) { return lower_extension(filename) == ".cue"; }

bool is_media_alias(std::string_view filename) {
    return library::is_cue_alias(filename);
}

std::string_view album_performer(std::string_view sanitized) {
    if (sanitized.starts_with("\xef\xbb\xbf")) sanitized.remove_prefix(3);
    while (!sanitized.empty()) {
        const auto end = sanitized.find('\n');
        auto line = sanitized.substr(0, end);
        sanitized.remove_prefix(end == sanitized.npos ? sanitized.size() : end + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        line = trim(line);
        const auto command = take_word(line);
        if (command == "TRACK") break;
        if (command != "PERFORMER" || line.empty()) continue;
        if (line.size() >= 2 && line.front() == '"' && line.back() == '"')
            return line.substr(1, line.size() - 2);
        return line;
    }
    return {};
}

Sheet sanitize(std::string_view bytes, const library::Source& cue_source, const std::vector<library::Source>& siblings,
    bool relink_same_basename) {
    if (!is_cue_filename(cue_source.path.name)) throw std::invalid_argument("仅可导入扩展名为 .cue 的分轨文件。");
    const auto decoded = decode(bytes);
    if (relink_same_basename) {
        std::size_t files = 0;
        for (std::string_view remaining(decoded); !remaining.empty();) {
            const auto end = remaining.find_first_of("\r\n");
            auto line = trim(remaining.substr(0, end));
            remaining.remove_prefix(end == remaining.npos ? remaining.size() : end + 1);
            if (upper_ascii(take_word(line)) == "FILE") ++files;
        }
        relink_same_basename = files == 1;
    }
    std::string_view remaining(decoded);
    Sheet sheet;
    // The SDK text loader decodes unmarked CUE data using the Windows ANSI code page.
    sheet.text = "\xef\xbb\xbf";
    sheet.text.reserve(decoded.size() + sheet.text.size());
    std::unordered_set<std::string> referenced;
    unsigned last_track = 0, current_index = 100, lines = 0;
    bool have_index_one = false, have_track_in_file = false;
    while (!remaining.empty()) {
        const auto line_end = remaining.find_first_of("\r\n");
        auto line = trim(remaining.substr(0, line_end));
        if (line_end == std::string_view::npos) remaining = {};
        else {
            const bool crlf = remaining.substr(line_end, 2) == "\r\n";
            remaining.remove_prefix(line_end + (crlf ? 2 : 1));
        }
        if (++lines > 4096 || line.size() > 8192) throw std::invalid_argument("CUE 的行数或行长度超过上限。");
        if (line.empty()) continue;
        const auto command = upper_ascii(take_word(line));
        if (command == "FILE") {
            if (!sheet.files.empty() && (!have_track_in_file || !have_index_one)) throw std::invalid_argument("CUE 的 FILE 缺少有效的音轨。");
            if (sheet.files.size() >= max_track) throw std::invalid_argument("CUE 引用的音频文件过多。");
            const auto name = file_argument(line);
            const auto type = upper_ascii(line);
            if (!plain_name(name)) throw std::invalid_argument("CUE 的 FILE 必须引用同一网盘目录中文件的文件名。");
            if (type != "WAVE" && type != "MP3" && type != "AIFF") throw std::invalid_argument("CUE 的 FILE 音频类型不受支持。");
            const auto& source = match_file(name, cue_source, siblings, relink_same_basename);
            const auto ext = lower_extension(source.path.name);
            if ((type == "MP3" && ext != ".mp3") || (type == "AIFF" && ext != ".aif" && ext != ".aiff")) {
                throw std::invalid_argument("CUE 的 FILE 类型和引用文件的扩展名不一致。");
            }
            if (!referenced.insert(source.path.fid).second) throw std::invalid_argument("CUE 重复声明了同一个音频文件。");
            const auto alias = "track-" + std::to_string(sheet.files.size() + 1) + ext;
            sheet.text += "FILE \"" + alias + "\" " + type + "\r\n";
            sheet.files.push_back({alias, source});
            have_track_in_file = false;
            have_index_one = false;
        } else {
            auto args = line;
            if (command == "TRACK") {
                const auto index = number(take_word(args));
                if (sheet.files.empty() || !index || *index <= last_track || *index > max_track ||
                    upper_ascii(args) != "AUDIO" || (have_track_in_file && !have_index_one)) {
                    throw std::invalid_argument("CUE 的 TRACK 必须是按顺序编号并包含 INDEX 01 的音频轨。");
                }
                last_track = *index;
                current_index = 100;
                have_track_in_file = true;
                have_index_one = false;
            } else if (command == "INDEX") {
                const auto index = number(take_word(args));
                if (!have_track_in_file || !index || *index > max_track || !valid_time(args) ||
                    (current_index != 100 && *index <= current_index)) {
                    throw std::invalid_argument("CUE 的 INDEX 编号或时间无效。");
                }
                current_index = *index;
                if (*index == 1) have_index_one = true;
            } else if (!harmless(command)) {
                throw std::invalid_argument("CUE 使用了不支持的指令，例如外部文本或路径引用。");
            }
            sheet.text += command;
            if (!line.empty()) {
                sheet.text.push_back(' ');
                sheet.text += line;
            }
            sheet.text += "\r\n";
        }
        if (sheet.text.size() > max_bytes) throw std::invalid_argument("CUE 改写后的文本超过 256 KiB。");
    }
    if (sheet.files.empty() || !have_track_in_file || !have_index_one) throw std::invalid_argument("CUE 未包含可播放的音轨。");
    return sheet;
}

} // namespace foo_quark::cue
