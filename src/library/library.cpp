#include "library.h"
#include "artwork.h"

#include <sqlite3.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <deque>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace foo_quark::library {
namespace {

constexpr std::string_view scheme = "quark://";
constexpr std::size_t max_filename = 2048;
constexpr std::uint32_t max_cache_mib = 4096;
constexpr std::size_t max_cue_bytes = 256 * 1024;
constexpr std::size_t max_scan_bytes = 2 * 1024 * 1024;
constexpr std::size_t max_cover_bytes = 8 * 1024 * 1024;

std::string sqlite_path(const std::filesystem::path& path) {
    // SQLite's portable filename API takes UTF-8 bytes.
    const auto utf8 = path.generic_u8string();
    return {reinterpret_cast<const char*>(utf8.data()), utf8.size()};
}

bool ascii_alnum(unsigned char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}

bool valid_id(std::string_view value) {
    return !value.empty() && value.size() <= 128 &&
        std::all_of(value.begin(), value.end(), [](unsigned char ch) {
            return ascii_alnum(ch) || ch == '_' || ch == '-';
        });
}

bool uri_unreserved(unsigned char ch) {
    return ascii_alnum(ch) || ch == '.' || ch == '_' || ch == '-' || ch == '~';
}

bool valid_utf8(std::string_view value) {
    for (std::size_t i = 0; i < value.size();) {
        const auto lead = static_cast<unsigned char>(value[i++]);
        if (lead < 0x80) continue;
        unsigned tails = 0;
        unsigned codepoint = 0;
        unsigned minimum = 0;
        if (lead >= 0xc2 && lead <= 0xdf) {
            tails = 1;
            codepoint = lead & 0x1f;
            minimum = 0x80;
        } else if (lead >= 0xe0 && lead <= 0xef) {
            tails = 2;
            codepoint = lead & 0x0f;
            minimum = 0x800;
        } else if (lead >= 0xf0 && lead <= 0xf4) {
            tails = 3;
            codepoint = lead & 0x07;
            minimum = 0x10000;
        } else {
            return false;
        }
        if (value.size() - i < tails) return false;
        for (unsigned j = 0; j < tails; ++j) {
            const auto ch = static_cast<unsigned char>(value[i++]);
            if ((ch & 0xc0) != 0x80) return false;
            codepoint = (codepoint << 6) | (ch & 0x3f);
        }
        if (codepoint < minimum || codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff)) {
            return false;
        }
    }
    return true;
}

bool valid_track_name(std::string_view name) {
    return name.size() <= max_filename && (is_music_filename(name) || name == "audio.qcue") && valid_utf8(name) &&
        std::none_of(name.begin(), name.end(), [](unsigned char ch) {
            return ch < 0x20 || ch == 0x7f || ch == '/' || ch == '\\';
        });
}

bool cue_extension(std::string_view name) {
    if (name.size() < 4) return false;
    name.remove_prefix(name.size() - 4);
    return name[0] == '.' && (name[1] == 'c' || name[1] == 'C') &&
        (name[2] == 'u' || name[2] == 'U') && (name[3] == 'e' || name[3] == 'E');
}

bool same_extension(std::string_view a, std::string_view b) {
    const auto first = a.rfind('.');
    const auto second = b.rfind('.');
    if (first == std::string_view::npos || second == std::string_view::npos) return false;
    const auto lowercase = [](char ch) { return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch; };
    a.remove_prefix(first);
    b.remove_prefix(second);
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
        [&](char lhs, char rhs) { return lowercase(lhs) == lowercase(rhs); });
}

void check_ids(std::string_view account, std::string_view fid) {
    if (!valid_id(account) || !valid_id(fid)) throw std::invalid_argument("无效的网盘文件标识。");
}

void check_text(std::string_view value, std::size_t limit) {
    if (value.size() > limit || value.find('\0') != std::string_view::npos || !valid_utf8(value)) {
        throw std::invalid_argument("文本过长或编码无效。");
    }
}

void validate_cue(const CueSheet& sheet, bool importing) {
    if (!valid_track_name(sheet.cue.path.name) || !cue_extension(sheet.cue.path.name) ||
        sheet.targets.empty() || sheet.targets.size() > 99) {
        throw std::invalid_argument("无效的夸克 CUE 分轨资料。");
    }
    check_ids(sheet.cue.path.account, sheet.cue.path.fid);
    check_text(sheet.text, max_cue_bytes);
    std::unordered_set<std::string_view> targets;
    for (const auto& target : sheet.targets) {
        const auto& source = target.source;
        check_ids(source.path.account, source.path.fid);
        const bool matches = same_extension(target.basename, source.path.name) && source.parent == sheet.cue.parent;
        if (!is_cue_alias(target.basename) || !targets.insert(target.basename).second ||
            !valid_track_name(source.path.name) || source.path.account != sheet.cue.path.account ||
            source.path.fid == sheet.cue.path.fid || (importing && !matches)) {
            throw std::invalid_argument("CUE 引用必须为同一网盘目录的音乐文件。");
        }
    }

    constexpr std::array other_commands{"CATALOG", "FLAGS", "INDEX", "ISRC", "PERFORMER",
        "POSTGAP", "PREGAP", "REM", "SONGWRITER", "TITLE", "TRACK"};
    std::string_view remaining = sheet.text;
    if (remaining.starts_with("\xEF\xBB\xBF")) remaining.remove_prefix(3);
    std::unordered_set<std::string_view> referenced;
    while (!remaining.empty()) {
        const auto newline = remaining.find('\n');
        auto line = remaining.substr(0, newline);
        if (newline == std::string_view::npos) remaining = {};
        else remaining.remove_prefix(newline + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.find_first_not_of(" \t") == std::string_view::npos) continue;
        line.remove_prefix(line.find_first_not_of(" \t"));
        if (std::any_of(line.begin(), line.end(), [](unsigned char ch) {
            return (ch < 0x20 && ch != '\t') || ch == 0x7f;
        })) throw std::invalid_argument("CUE 文本包含无效字符。");
        const auto directive = line.substr(0, line.find_first_of(" \t"));
        if (directive == "FILE") {
            if (!line.starts_with("FILE \"")) throw std::invalid_argument("CUE 文件引用格式无效。");
            line.remove_prefix(6);
            const auto end = line.find('"');
            if (end == std::string_view::npos) throw std::invalid_argument("CUE 文件引用格式无效。");
            const auto basename = line.substr(0, end);
            const auto type = line.substr(end + 1);
            if (!targets.contains(basename) || (type != " WAVE" && type != " MP3" && type != " AIFF")) {
                throw std::invalid_argument("CUE 引用了无法解析的网盘音乐文件。");
            }
            referenced.insert(basename);
        } else if (std::find(other_commands.begin(), other_commands.end(), directive) == other_commands.end()) {
            throw std::invalid_argument("CUE 文本含有不支持的指令。");
        }
    }
    if (referenced.size() != targets.size()) throw std::invalid_argument("CUE 文件映射不完整。");
}

int hex_digit(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

std::string escape_uri(std::string_view value, bool keep_slashes = false) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string escaped;
    escaped.reserve(value.size());
    for (const unsigned char ch : value) {
        if (uri_unreserved(ch) || (keep_slashes && (ch == '/' || ch == ':'))) {
            escaped += static_cast<char>(ch);
        } else {
            escaped += '%';
            escaped += hex[ch >> 4];
            escaped += hex[ch & 15];
        }
    }
    return escaped;
}

[[noreturn]] void database_error(int code) {
    // SQLite diagnostic strings can include names and paths supplied by the user.
    throw std::runtime_error("夸克工作区数据库操作失败（SQLite " + std::to_string(code) + "）。");
}

void check_sql(int rc) {
    if (rc != SQLITE_OK) database_error(rc);
}

void exec(sqlite3* db, const char* sql) {
    check_sql(sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}

class Statement {
public:
    Statement(sqlite3* db, const char* sql) {
        check_sql(sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr));
    }
    ~Statement() { sqlite3_finalize(stmt_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    void bind(int i, std::string_view value) {
        check_sql(sqlite3_bind_text64(stmt_, i, value.empty() ? "" : value.data(), value.size(),
            SQLITE_TRANSIENT, SQLITE_UTF8));
    }
    void bind(int i, Id value) { check_sql(sqlite3_bind_int64(stmt_, i, value)); }
    void blob(int i, const std::vector<std::uint8_t>& value) {
        check_sql(sqlite3_bind_blob64(stmt_, i, value.data(), value.size(), SQLITE_TRANSIENT));
    }
    void bind_optional_id(int i, Id value) {
        if (value == 0) check_sql(sqlite3_bind_null(stmt_, i));
        else bind(i, value);
    }
    bool row() {
        const int rc = sqlite3_step(stmt_);
        if (rc == SQLITE_ROW) return true;
        if (rc == SQLITE_DONE) return false;
        database_error(rc);
    }
    void run() {
        if (row()) database_error(SQLITE_MISUSE);
        reset();
    }
    void reset() {
        check_sql(sqlite3_reset(stmt_));
        check_sql(sqlite3_clear_bindings(stmt_));
    }
    Id integer(int column) const { return sqlite3_column_int64(stmt_, column); }
    std::string string(int column) const {
        const auto* value = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, column));
        const int size = sqlite3_column_bytes(stmt_, column);
        return value == nullptr ? std::string{} : std::string(value, size);
    }
    std::vector<std::uint8_t> blob(int column) const {
        const auto* value = static_cast<const std::uint8_t*>(sqlite3_column_blob(stmt_, column));
        const auto size = sqlite3_column_bytes(stmt_, column);
        return value && size > 0 ? std::vector<std::uint8_t>(value, value + size) : std::vector<std::uint8_t>{};
    }

private:
    sqlite3_stmt* stmt_ = nullptr;
};

class Transaction {
public:
    explicit Transaction(sqlite3* db) : db_(db) { exec(db_, "BEGIN IMMEDIATE"); }
    ~Transaction() {
        if (db_ != nullptr) sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    void commit() {
        exec(db_, "COMMIT");
        db_ = nullptr;
    }
private:
    sqlite3* db_;
};

constexpr int application_id = 0x4651524B;
constexpr int schema_version = 5;

constexpr char create_schema[] = R"SQL(
CREATE TABLE tracks (
    account TEXT NOT NULL,
    fid TEXT NOT NULL,
    filename TEXT NOT NULL,
    parent TEXT NOT NULL,
    size INTEGER NOT NULL CHECK (size > 0),
    modified INTEGER NOT NULL CHECK (modified >= 0),
    title TEXT NOT NULL DEFAULT '',
    artist TEXT NOT NULL DEFAULT '',
    album TEXT NOT NULL DEFAULT '',
    category TEXT NOT NULL DEFAULT '',
    favorite INTEGER NOT NULL DEFAULT 0 CHECK (favorite IN (0, 1)),
    PRIMARY KEY (account, fid)
) STRICT, WITHOUT ROWID;
CREATE TABLE playlists (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    name TEXT NOT NULL,
    rank INTEGER NOT NULL CHECK (rank >= 0)
) STRICT;
CREATE INDEX playlist_order ON playlists(rank, id);
CREATE TABLE entries (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    playlist_id INTEGER NOT NULL REFERENCES playlists(id) ON DELETE CASCADE,
    account TEXT NOT NULL,
    fid TEXT NOT NULL,
    subsong INTEGER NOT NULL CHECK (subsong BETWEEN 0 AND 4294967295),
    rank INTEGER NOT NULL CHECK (rank >= 0),
    FOREIGN KEY (account, fid) REFERENCES tracks(account, fid)
) STRICT;
CREATE INDEX entry_order ON entries(playlist_id, rank, id);
CREATE TABLE play_history (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    account TEXT NOT NULL,
    fid TEXT NOT NULL,
    subsong INTEGER NOT NULL CHECK (subsong BETWEEN 0 AND 4294967295),
    played_at INTEGER NOT NULL,
    FOREIGN KEY (account, fid) REFERENCES tracks(account, fid)
) STRICT;
CREATE TABLE workspace (
    id INTEGER PRIMARY KEY CHECK (id = 1),
    cloud_workspace INTEGER NOT NULL CHECK (cloud_workspace IN (0, 1)),
    playlist_id INTEGER REFERENCES playlists(id) ON DELETE SET NULL,
    entry_id INTEGER REFERENCES entries(id) ON DELETE SET NULL,
    cache_mib INTEGER NOT NULL CHECK (cache_mib BETWEEN 0 AND 4096),
    playback_position_ms INTEGER NOT NULL DEFAULT -1 CHECK (playback_position_ms >= -1),
    scroll_row INTEGER NOT NULL DEFAULT -1 CHECK (scroll_row >= -1)
) STRICT;
INSERT INTO workspace(id, cloud_workspace, cache_mib) VALUES (1, 0, 512);
PRAGMA application_id = 0x4651524B;
PRAGMA user_version = 1;
)SQL";

constexpr char add_subsong_schema[] = R"SQL(
CREATE TABLE subsong_tags (
    account TEXT NOT NULL,
    fid TEXT NOT NULL,
    subsong INTEGER NOT NULL CHECK (subsong BETWEEN 1 AND 4294967295),
    title TEXT NOT NULL,
    artist TEXT NOT NULL,
    album TEXT NOT NULL,
    PRIMARY KEY (account, fid, subsong),
    FOREIGN KEY (account, fid) REFERENCES tracks(account, fid)
) STRICT, WITHOUT ROWID;
ALTER TABLE entries ADD COLUMN subsong_expanded INTEGER NOT NULL DEFAULT 0 CHECK (subsong_expanded IN (0, 1));
PRAGMA user_version = 2;
)SQL";

constexpr char add_cue_schema[] = R"SQL(
CREATE TABLE cue_sheets (
    account TEXT NOT NULL,
    cue_fid TEXT NOT NULL,
    text TEXT NOT NULL CHECK (length(CAST(text AS BLOB)) BETWEEN 1 AND 262144),
    PRIMARY KEY (account, cue_fid),
    FOREIGN KEY (account, cue_fid) REFERENCES tracks(account, fid)
) STRICT, WITHOUT ROWID;
CREATE TABLE cue_targets (
    account TEXT NOT NULL,
    cue_fid TEXT NOT NULL,
    basename TEXT NOT NULL,
    target_fid TEXT NOT NULL,
    PRIMARY KEY (account, cue_fid, basename),
    FOREIGN KEY (account, cue_fid) REFERENCES cue_sheets(account, cue_fid) ON DELETE CASCADE,
    FOREIGN KEY (account, target_fid) REFERENCES tracks(account, fid)
) STRICT, WITHOUT ROWID;
PRAGMA user_version = 3;
)SQL";

constexpr char add_rating_schema[] = R"SQL(
CREATE TABLE track_ratings (
    account TEXT NOT NULL,
    fid TEXT NOT NULL,
    subsong INTEGER NOT NULL CHECK (subsong BETWEEN 0 AND 4294967295),
    stars INTEGER NOT NULL CHECK (stars BETWEEN 1 AND 5),
    PRIMARY KEY (account, fid, subsong),
    FOREIGN KEY (account, fid) REFERENCES tracks(account, fid) ON DELETE CASCADE
) STRICT, WITHOUT ROWID;
PRAGMA user_version = 4;
)SQL";

constexpr char add_scan_schema[] = R"SQL(
CREATE TABLE scan_sources (
    account TEXT NOT NULL, fid TEXT NOT NULL, size INTEGER NOT NULL, modified INTEGER NOT NULL,
    scanner INTEGER NOT NULL CHECK(scanner = 1), status TEXT NOT NULL,
    checked_at INTEGER NOT NULL, payload TEXT NOT NULL DEFAULT '',
    PRIMARY KEY(account, fid),
    FOREIGN KEY(account,fid) REFERENCES tracks(account,fid) ON DELETE CASCADE,
    CHECK(length(CAST(payload AS BLOB)) <= 2097152)
) STRICT, WITHOUT ROWID;
CREATE TABLE cover_cache (
    account TEXT NOT NULL, fid TEXT NOT NULL, size INTEGER NOT NULL, modified INTEGER NOT NULL,
    mime TEXT NOT NULL, bytes BLOB NOT NULL CHECK(length(bytes) BETWEEN 1 AND 8388608),
    touched INTEGER NOT NULL, PRIMARY KEY(account,fid),
    FOREIGN KEY(account,fid) REFERENCES tracks(account,fid) ON DELETE CASCADE
) STRICT, WITHOUT ROWID;
PRAGMA user_version = 5;
)SQL";

Id single_integer(sqlite3* db, const char* sql) {
    Statement stmt(db, sql);
    if (!stmt.row()) database_error(SQLITE_CORRUPT);
    return stmt.integer(0);
}

void snapshot_before_upgrade(const std::filesystem::path& path, Id version) {
    // The caller holds BEGIN IMMEDIATE. Read through a separate connection so
    // the backup can run while the write reservation excludes competing upgrades.
    using Connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)>;
    const auto open = [](const std::filesystem::path& file, int flags) {
        sqlite3* ptr = nullptr;
        const auto rc = sqlite3_open_v2(sqlite_path(file).c_str(), &ptr, flags, nullptr);
        Connection db(ptr, sqlite3_close_v2);
        check_sql(rc);
        check_sql(sqlite3_busy_timeout(db.get(), 5000));
        return db;
    };
    const auto root = path.parent_path() / "schema-backups";
    std::filesystem::create_directories(root);
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto prefix = "pre-v5-from-v" + std::to_string(version) + "-" +
        std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
    auto folder = root / prefix;
    for (unsigned suffix = 1; !std::filesystem::create_directory(folder); ++suffix) {
        folder = root / (prefix + "-" + std::to_string(suffix));
    }
    const auto temporary = folder / "library.sqlite3.partial";
    try {
        {
            const auto source = open(path, SQLITE_OPEN_READONLY);
            const auto destination = open(temporary, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
            exec(destination.get(), "PRAGMA synchronous = FULL");
            auto* backup = sqlite3_backup_init(destination.get(), "main", source.get(), "main");
            if (!backup) database_error(sqlite3_errcode(destination.get()));
            const auto step = sqlite3_backup_step(backup, -1);
            const auto finish = sqlite3_backup_finish(backup);
            if (step != SQLITE_DONE) database_error(step);
            check_sql(finish);
            exec(destination.get(), "PRAGMA journal_mode = DELETE");
            Statement integrity(destination.get(), "PRAGMA integrity_check");
            Statement foreign_keys(destination.get(), "PRAGMA foreign_key_check");
            if (!integrity.row() || integrity.string(0) != "ok" || integrity.row() || foreign_keys.row() ||
                single_integer(destination.get(), "PRAGMA application_id") != application_id ||
                single_integer(destination.get(), "PRAGMA user_version") != version) {
                database_error(SQLITE_CORRUPT);
            }
        }
        std::filesystem::rename(temporary, folder / "library.sqlite3");
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        std::filesystem::remove(folder, ignored);
        throw;
    }
}

constexpr char track_columns[] =
    "t.account, t.fid, t.filename, t.parent, t.size, t.modified, "
    "t.title, t.artist, t.album, t.category, t.favorite ";

constexpr char subsong_track_columns[] =
    "t.account, t.fid, t.filename, t.parent, t.size, t.modified, "
    "coalesce(nullif(s.title, ''), t.title), coalesce(nullif(s.artist, ''), t.artist), "
    "coalesce(nullif(s.album, ''), t.album), t.category, t.favorite ";

Track read_track(const Statement& stmt, int first = 0) {
    return {{ {stmt.string(first), stmt.string(first + 1), stmt.string(first + 2)},
        stmt.string(first + 3), stmt.integer(first + 4), stmt.integer(first + 5) },
        {stmt.string(first + 6), stmt.string(first + 7), stmt.string(first + 8), stmt.string(first + 9)},
        stmt.integer(first + 10) != 0};
}

Source read_source(const Statement& stmt, int first = 0) {
    return {{stmt.string(first), stmt.string(first + 1), stmt.string(first + 2)},
        stmt.string(first + 3), stmt.integer(first + 4), stmt.integer(first + 5)};
}

using Json = nlohmann::json;

bool current_source(sqlite3* db, const Source& source) {
    Statement query(db, "SELECT filename FROM tracks WHERE account=?1 AND fid=?2 AND parent=?3 AND size=?4 AND modified=?5");
    query.bind(1, source.path.account);
    query.bind(2, source.path.fid);
    query.bind(3, source.parent);
    query.bind(4, source.size);
    query.bind(5, source.modified);
    return query.row() && same_extension(query.string(0), source.path.name);
}

void validate_scan(const ScanSnapshot& scan) {
    if (scan.tracks.empty() || scan.tracks.size() > 4096 || scan.dependencies.size() > 99)
        throw std::invalid_argument("音乐扫描结果的分轨或引用数量无效。");
    std::unordered_set<std::uint32_t> subsongs;
    for (const auto& track : scan.tracks) {
        if (!std::isfinite(track.duration) || track.duration < 0 || !subsongs.insert(track.subsong).second)
            throw std::invalid_argument("音乐扫描结果的时长或分轨无效。");
        for (const auto* fields : {&track.tags, &track.info}) {
            if (fields->size() > 1024) throw std::invalid_argument("音乐字段数量超限。");
            for (const auto& field : *fields) {
                check_text(field.name, 1024);
                if (field.name.empty() || field.values.empty() || field.values.size() > 1024)
                    throw std::invalid_argument("音乐字段无效。");
                for (const auto& value : field.values) check_text(value, 16384);
            }
        }
    }
    for (const auto& target : scan.dependencies) {
        check_ids(target.path.account, target.path.fid);
        if (target.path.account != scan.source.path.account || target.path.fid == scan.source.path.fid ||
            target.parent != scan.source.parent || target.size <= 0 || target.modified < 0 ||
            !valid_track_name(target.path.name))
            throw std::invalid_argument("扫描结果包含无效的 CUE 源。");
    }
}

std::string encode_scan(const ScanSnapshot& scan) {
    validate_scan(scan);
    Json tracks = Json::array(), dependencies = Json::array();
    const auto fields_json = [](const std::vector<MetadataField>& fields) {
        Json result = Json::array();
        for (const auto& field : fields) result.push_back(Json::array({field.name, field.values}));
        return result;
    };
    for (const auto& track : scan.tracks) {
        tracks.push_back(Json::array({track.subsong, track.duration, fields_json(track.tags), fields_json(track.info)}));
    }
    for (const auto& target : scan.dependencies) {
        dependencies.push_back(Json::array({target.path.fid, target.path.name, target.size, target.modified}));
    }
    auto result = Json::array({std::move(tracks), std::move(dependencies), scan.source.parent}).dump();
    if (result.size() > max_scan_bytes) throw std::invalid_argument("单个文件的音乐扫描记录超过 2 MiB。");
    return result;
}

ScanSnapshot decode_scan(Source source, const std::string& payload) {
    const auto root = Json::parse(payload, [](int depth, Json::parse_event_t, Json&) { return depth <= 8; });
    if (!root.is_array() || root.size() != 3) throw std::invalid_argument("扫描格式无效。");
    source.parent = root.at(2).get<std::string>();
    if (!valid_id(source.parent)) throw std::invalid_argument("扫描目录无效。");
    ScanSnapshot scan{source, {}, {}};
    const auto read_fields = [](const Json& fields) {
        std::vector<MetadataField> result;
        for (const auto& field : fields) {
            result.push_back({field.at(0).get<std::string>(), field.at(1).get<std::vector<std::string>>()});
        }
        return result;
    };
    for (const auto& track : root.at(0)) {
        const auto& index = track.at(0);
        if (!index.is_number_unsigned() || index.get<std::uint64_t>() > UINT32_MAX)
            throw std::invalid_argument("扫描轨号无效。");
        scan.tracks.push_back({index.get<std::uint32_t>(), track.at(1).get<double>(),
            read_fields(track.at(2)), read_fields(track.at(3))});
    }
    for (const auto& target : root.at(1)) {
        scan.dependencies.push_back({{source.path.account, target.at(0).get<std::string>(),
            target.at(1).get<std::string>()}, source.parent, target.at(2).get<Id>(), target.at(3).get<Id>()});
    }
    validate_scan(scan);
    return scan;
}

void trim_scan_cache(sqlite3* db) {
    exec(db, R"SQL(
DELETE FROM scan_sources WHERE (account, fid) IN (
    SELECT account, fid FROM (
        SELECT account, fid, row_number() OVER recency AS rows_used,
            sum(length(CAST(payload AS BLOB))) OVER (recency ROWS UNBOUNDED PRECEDING) AS bytes_used
        FROM scan_sources WINDOW recency AS (ORDER BY checked_at DESC, account DESC, fid DESC)
    ) WHERE rows_used > 32768 OR bytes_used > 134217728
);
)SQL");
}

void trim_cover_cache(sqlite3* db) {
    exec(db, R"SQL(
DELETE FROM cover_cache WHERE (account, fid) IN (
    SELECT account, fid FROM (
        SELECT account, fid, row_number() OVER recency AS rows_used,
            sum(length(bytes)) OVER (recency ROWS UNBOUNDED PRECEDING) AS bytes_used
        FROM cover_cache WINDOW recency AS (ORDER BY touched DESC, account DESC, fid DESC)
    ) WHERE rows_used > 4096 OR bytes_used > 67108864
);
)SQL");
}

Id clock_tick() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

bool valid_cover(const CoverAsset& cover) {
    constexpr std::array<std::uint8_t, 8> png{0x89, 'P', 'N', 'G', 0xd, 0xa, 0x1a, 0xa};
    const auto& bytes = cover.bytes;
    if (bytes.size() > max_cover_bytes) return false;
    if (cover.mime == "image/png")
        return bytes.size() >= png.size() && std::equal(png.begin(), png.end(), bytes.begin());
    return cover.mime == "image/jpeg" && bytes.size() >= 3 &&
        bytes[0] == 0xff && bytes[1] == 0xd8 && bytes[2] == 0xff;
}

void verify_cue_database(sqlite3* db) {
    Statement sheets(db, "SELECT t.account, t.fid, t.filename, t.parent, t.size, t.modified, c.text "
        "FROM cue_sheets c JOIN tracks t ON t.account = c.account AND t.fid = c.cue_fid");
    while (sheets.row()) {
        CueSheet sheet{read_source(sheets), sheets.string(6), {}};
        Statement targets(db, "SELECT t.account, t.fid, t.filename, t.parent, t.size, t.modified, c.basename "
            "FROM cue_targets c JOIN tracks t ON t.account = c.account AND t.fid = c.target_fid "
            "WHERE c.account = ?1 AND c.cue_fid = ?2");
        targets.bind(1, sheet.cue.path.account);
        targets.bind(2, sheet.cue.path.fid);
        while (targets.row()) {
            if (sheet.targets.size() == 99) throw std::invalid_argument("CUE 文件映射数量超限。");
            sheet.targets.push_back({targets.string(6), read_source(targets)});
        }
        // A later import can update the parent of a target that moved. Its stale
        // mapping remains in the backup, and cue_source() checks the current parent.
        validate_cue(sheet, false);
    }
}

void upsert_sources(sqlite3* db, const std::vector<Source>& sources) {
    Statement stmt(db, R"SQL(
INSERT INTO tracks(account, fid, filename, parent, size, modified) VALUES (?1, ?2, ?3, ?4, ?5, ?6)
ON CONFLICT(account, fid) DO UPDATE SET
    filename = excluded.filename, parent = excluded.parent, size = excluded.size, modified = excluded.modified
WHERE excluded.modified >= tracks.modified
)SQL");
    for (const auto& source : sources) {
        const auto& path = source.path;
        check_ids(path.account, path.fid);
        if (!valid_id(source.parent) || !valid_track_name(path.name) || source.size <= 0 || source.modified < 0) {
            throw std::invalid_argument("无效的网盘音乐文件资料。");
        }
        stmt.bind(1, path.account);
        stmt.bind(2, path.fid);
        stmt.bind(3, path.name);
        stmt.bind(4, source.parent);
        stmt.bind(5, source.size);
        stmt.bind(6, source.modified);
        stmt.run();
    }
}

void require_playlist(sqlite3* db, Id id) {
    Statement stmt(db, "SELECT 1 FROM playlists WHERE id = ?1");
    stmt.bind(1, id);
    if (!stmt.row()) throw std::invalid_argument("云端播放列表已不存在。");
}

std::vector<Id> append_entries(sqlite3* db, Id playlist, const std::vector<TrackRef>& refs) {
    require_playlist(db, playlist);
    Statement stmt(db, R"SQL(
INSERT INTO entries(playlist_id, account, fid, subsong, rank)
VALUES (?1, ?2, ?3, ?4, (SELECT coalesce(max(rank) + 1, 0) FROM entries WHERE playlist_id = ?1))
)SQL");
    std::vector<Id> ids;
    ids.reserve(refs.size());
    for (const auto& ref : refs) {
        check_ids(ref.account, ref.fid);
        stmt.bind(1, playlist);
        stmt.bind(2, ref.account);
        stmt.bind(3, ref.fid);
        stmt.bind(4, ref.subsong);
        stmt.run();
        ids.push_back(sqlite3_last_insert_rowid(db));
    }
    return ids;
}

void reorder(Statement& read, Statement& update, Id id, std::size_t index) {
    std::vector<Id> ids;
    while (read.row()) ids.push_back(read.integer(0));
    const auto old = std::find(ids.begin(), ids.end(), id);
    if (old == ids.end() || index >= ids.size()) throw std::invalid_argument("无效的排序位置。");
    ids.erase(old);
    ids.insert(ids.begin() + index, id);
    for (std::size_t i = 0; i < ids.size(); ++i) {
        update.bind(1, static_cast<Id>(i));
        update.bind(2, ids[i]);
        update.run();
    }
}

}  // namespace

bool is_iso_filename(std::string_view name) {
    if (name.size() <= 4) return false;
    const auto extension = name.substr(name.size() - 4);
    return extension[0] == '.' && (extension[1] == 'I' || extension[1] == 'i') &&
        (extension[2] == 'S' || extension[2] == 's') && (extension[3] == 'O' || extension[3] == 'o');
}

bool is_music_filename(std::string_view name) {
    constexpr std::array<std::string_view, 24> known{
        ".flac", ".wav", ".ape", ".alac", ".m4a", ".mp3", ".aac", ".dsf", ".dff", ".cue",
        ".wv", ".ogg", ".opus", ".aif", ".aiff", ".mka", ".mpc", ".wma", ".tak", ".tta",
        ".m4b", ".mp2", ".oga", ".iso"
    };
    const auto dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || name.size() - dot > 5) return false;
    std::string extension(name.substr(dot));
    for (char& ch : extension) {
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    }
    return std::find(known.begin(), known.end(), extension) != known.end();
}

bool is_cue_alias(std::string_view basename) {
    constexpr std::string_view prefix = "track-";
    if (!basename.starts_with(prefix) || !is_music_filename(basename) || cue_extension(basename) ||
        is_iso_filename(basename)) return false;
    const auto dot = basename.rfind('.');
    if (dot < prefix.size() + 1 || dot > prefix.size() + 2) return false;
    const auto ordinal = basename.substr(prefix.size(), dot - prefix.size());
    return ordinal.front() != '0' && std::all_of(ordinal.begin(), ordinal.end(), [](char ch) {
        return ch >= '0' && ch <= '9';
    }) && std::none_of(basename.begin() + dot, basename.end(), [](char ch) {
        return ch >= 'A' && ch <= 'Z';
    });
}

std::string make_track_uri(const TrackPath& path) {
    check_ids(path.account, path.fid);
    if (!valid_track_name(path.name)) throw std::invalid_argument("无效的音乐文件名。");
    return std::string(scheme) + path.account + "/" + path.fid + "/" + escape_uri(path.name);
}

std::optional<TrackPath> parse_track_uri(std::string_view uri) {
    if (uri.substr(0, scheme.size()) != scheme || uri.size() > scheme.size() + 258 + 3 * max_filename) {
        return std::nullopt;
    }
    uri.remove_prefix(scheme.size());
    const auto first = uri.find('/');
    if (first == std::string_view::npos) return std::nullopt;
    const auto second = uri.find('/', first + 1);
    if (second == std::string_view::npos) return std::nullopt;
    const auto account = uri.substr(0, first);
    const auto fid = uri.substr(first + 1, second - first - 1);
    if (!valid_id(account) || !valid_id(fid)) return std::nullopt;

    std::string name;
    for (std::size_t i = second + 1; i < uri.size(); ++i) {
        if (uri_unreserved(static_cast<unsigned char>(uri[i]))) {
            name += uri[i];
            continue;
        }
        if (uri[i] != '%' || uri.size() - i < 3) return std::nullopt;
        const int high = hex_digit(uri[++i]);
        const int low = hex_digit(uri[++i]);
        if (high < 0 || low < 0) return std::nullopt;
        name += static_cast<char>((high << 4) | low);
    }
    if (!valid_track_name(name)) return std::nullopt;
    return TrackPath{std::string(account), std::string(fid), std::move(name)};
}

struct Library::Impl {
    explicit Impl(const std::filesystem::path& path) {
        if (path.empty()) throw std::invalid_argument("夸克工作区数据库路径为空。");
        const auto dir = path.parent_path();
        if (!dir.empty()) std::filesystem::create_directories(dir);
        const auto absolute = std::filesystem::absolute(path);
        const auto filename = sqlite_path(absolute);
        sqlite3* handle = nullptr;
        const int rc = sqlite3_open_v2(filename.c_str(), &handle,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX | SQLITE_OPEN_URI, nullptr);
        db.reset(handle);
        check_sql(rc);
        check_sql(sqlite3_busy_timeout(db.get(), 5000));
        check_sql(sqlite3_db_config(db.get(), SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr));
        check_sql(sqlite3_db_config(db.get(), SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr));
        exec(db.get(), "PRAGMA foreign_keys = ON; PRAGMA synchronous = FULL");
        Transaction tx(db.get());
        const auto version = single_integer(db.get(), "PRAGMA user_version");
        const auto id = single_integer(db.get(), "PRAGMA application_id");
        const bool fresh = version == 0 && id == 0 &&
            single_integer(db.get(), "SELECT count(*) FROM sqlite_schema") == 0;
        if (!fresh && (id != application_id || version < 1 || version > schema_version)) {
            throw std::runtime_error("夸克工作区数据库格式或版本不受支持。");
        }
        if (!fresh && version < schema_version) snapshot_before_upgrade(absolute, version);
        if (fresh) exec(db.get(), create_schema);
        if (version < 2) exec(db.get(), add_subsong_schema);
        if (version < 3) exec(db.get(), add_cue_schema);
        if (version < 4) exec(db.get(), add_rating_schema);
        if (version < 5) exec(db.get(), add_scan_schema);
        tx.commit();
    }

    std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> db{nullptr, sqlite3_close_v2};
    mutable std::mutex mutex;
};

Library::Library(const std::filesystem::path& path) : impl_(std::make_unique<Impl>(path)) {}
Library::~Library() = default;

std::vector<Playlist> Library::playlists() const {
    const std::lock_guard lock(impl_->mutex);
    Statement stmt(impl_->db.get(), "SELECT id, name FROM playlists ORDER BY rank, id");
    std::vector<Playlist> result;
    while (stmt.row()) result.push_back({stmt.integer(0), stmt.string(1)});
    return result;
}

Id Library::create_playlist(std::string_view name) {
    check_text(name, 2048);
    if (name.empty()) throw std::invalid_argument("播放列表名称不能为空。");
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Statement stmt(db, "INSERT INTO playlists(name, rank) SELECT ?1, coalesce(max(rank) + 1, 0) FROM playlists");
    stmt.bind(1, name);
    stmt.run();
    return sqlite3_last_insert_rowid(db);
}

void Library::rename_playlist(Id id, std::string_view name) {
    check_text(name, 2048);
    if (name.empty()) throw std::invalid_argument("播放列表名称不能为空。");
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Statement stmt(db, "UPDATE playlists SET name = ?1 WHERE id = ?2");
    stmt.bind(1, name);
    stmt.bind(2, id);
    stmt.run();
    if (sqlite3_changes(db) != 1) throw std::invalid_argument("云端播放列表已不存在。");
}

void Library::remove_playlist(Id id) {
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    Statement selection(db, "UPDATE workspace SET playback_position_ms = -1, scroll_row = -1 WHERE playlist_id = ?1");
    selection.bind(1, id);
    selection.run();
    Statement stmt(db, "DELETE FROM playlists WHERE id = ?1");
    stmt.bind(1, id);
    stmt.run();
    tx.commit();
}

void Library::move_playlist(Id id, std::size_t index) {
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    Statement read(db, "SELECT id FROM playlists ORDER BY rank, id");
    Statement update(db, "UPDATE playlists SET rank = ?1 WHERE id = ?2");
    reorder(read, update, id, index);
    tx.commit();
}

std::vector<PlaylistEntry> Library::playlist_entries(Id playlist) const {
    const std::lock_guard lock(impl_->mutex);
    const auto sql = std::string("SELECT e.id, e.subsong, ") + subsong_track_columns +
        "FROM entries e JOIN tracks t USING(account, fid) LEFT JOIN subsong_tags s "
        "ON s.account = e.account AND s.fid = e.fid AND s.subsong = e.subsong "
        "WHERE e.playlist_id = ?1 ORDER BY e.rank, e.id";
    Statement stmt(impl_->db.get(), sql.c_str());
    stmt.bind(1, playlist);
    std::vector<PlaylistEntry> result;
    while (stmt.row()) {
        result.push_back({stmt.integer(0), read_track(stmt, 2), static_cast<std::uint32_t>(stmt.integer(1))});
    }
    return result;
}

std::vector<Id> Library::add_tracks(Id playlist, const std::vector<Source>& tracks) {
    std::vector<TrackRef> refs;
    refs.reserve(tracks.size());
    for (const auto& track : tracks) refs.push_back({track.path.account, track.path.fid});
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    library::upsert_sources(db, tracks);
    auto ids = append_entries(db, playlist, refs);
    tx.commit();
    return ids;
}

std::vector<Id> Library::add_entries(Id playlist, const std::vector<TrackRef>& tracks) {
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    auto ids = append_entries(db, playlist, tracks);
    tx.commit();
    return ids;
}

void Library::replace_imported_subsongs(Id playlist, Id entry, const std::vector<TrackRef>& tracks) {
    if (tracks.empty()) return;
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    std::string account, fid;
    Id rank = 0;
    {
        Statement source(db, "SELECT account, fid, rank FROM entries "
            "WHERE playlist_id = ?1 AND id = ?2 AND subsong = 0 AND subsong_expanded = 0");
        source.bind(1, playlist);
        source.bind(2, entry);
        if (!source.row()) return;
        account = source.string(0);
        fid = source.string(1);
        rank = source.integer(2);
    }
    std::unordered_set<std::uint32_t> seen;
    for (const auto& track : tracks) {
        if (track.account != account || track.fid != fid || !seen.insert(track.subsong).second) {
            throw std::invalid_argument("无效的音乐分轨。");
        }
    }
    Statement replacement(db, "UPDATE entries SET subsong = ?1, subsong_expanded = 1 WHERE id = ?2");
    replacement.bind(1, tracks.front().subsong);
    replacement.bind(2, entry);
    replacement.run();
    if (tracks.size() > 1) {
        Statement shift(db, "UPDATE entries SET rank = rank + ?1 WHERE playlist_id = ?2 AND rank > ?3");
        shift.bind(1, static_cast<Id>(tracks.size() - 1));
        shift.bind(2, playlist);
        shift.bind(3, rank);
        shift.run();
        Statement insert(db, "INSERT INTO entries(playlist_id, account, fid, subsong, rank, subsong_expanded) "
            "VALUES (?1, ?2, ?3, ?4, ?5, 1)");
        for (std::size_t index = 1; index < tracks.size(); ++index) {
            insert.bind(1, playlist);
            insert.bind(2, account);
            insert.bind(3, fid);
            insert.bind(4, tracks[index].subsong);
            insert.bind(5, rank + static_cast<Id>(index));
            insert.run();
        }
    }
    tx.commit();
}

void Library::remove_entries(Id playlist, const std::vector<Id>& entries) {
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    Statement selection(db,
        "UPDATE workspace SET playback_position_ms = -1 WHERE playlist_id = ?1 AND entry_id = ?2");
    Statement stmt(db, "DELETE FROM entries WHERE playlist_id = ?1 AND id = ?2");
    for (const auto id : entries) {
        selection.bind(1, playlist);
        selection.bind(2, id);
        selection.run();
        stmt.bind(1, playlist);
        stmt.bind(2, id);
        stmt.run();
    }
    tx.commit();
}

void Library::move_entry(Id playlist, Id entry, std::size_t index) {
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    Statement read(db, "SELECT id FROM entries WHERE playlist_id = ?1 ORDER BY rank, id");
    read.bind(1, playlist);
    Statement update(db, "UPDATE entries SET rank = ?1 WHERE id = ?2");
    reorder(read, update, entry, index);
    tx.commit();
}

void Library::move_entries(Id from, Id to, const std::vector<Id>& entries) {
    if (from == to || entries.empty()) return;
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    require_playlist(db, to);
    Statement reset_selection(db, R"SQL(
UPDATE workspace SET entry_id = NULL, playback_position_ms = -1
WHERE playlist_id = ?1 AND entry_id = ?2
)SQL");
    Statement move(db, R"SQL(
UPDATE entries SET playlist_id = ?1,
    rank = (SELECT coalesce(max(rank) + 1, 0) FROM entries WHERE playlist_id = ?1)
WHERE playlist_id = ?2 AND id = ?3
)SQL");
    for (const auto id : entries) {
        reset_selection.bind(1, from);
        reset_selection.bind(2, id);
        reset_selection.run();
        move.bind(1, to);
        move.bind(2, from);
        move.bind(3, id);
        move.run();
        if (sqlite3_changes(db) != 1) throw std::invalid_argument("要移动的歌曲已不在源播放列表中。");
    }
    tx.commit();
}

namespace {

struct ProjectionSnapshot {
    std::vector<PlaylistProjection> lists;
    std::vector<std::vector<Id>> entries;
};

ProjectionSnapshot read_projection(sqlite3* db) {
    Statement lists(db, "SELECT id, name FROM playlists ORDER BY rank, id");
    Statement entries(db, "SELECT id, account, fid, subsong FROM entries "
        "WHERE playlist_id = ?1 ORDER BY rank, id");
    ProjectionSnapshot result;
    while (lists.row()) {
        auto& list = result.lists.emplace_back(PlaylistProjection{lists.integer(0), lists.string(1), {}});
        auto& ids = result.entries.emplace_back();
        entries.bind(1, list.id);
        while (entries.row()) {
            ids.push_back(entries.integer(0));
            list.tracks.push_back({entries.string(1), entries.string(2),
                static_cast<std::uint32_t>(entries.integer(3))});
        }
        entries.reset();
    }
    return result;
}

using TrackKey = std::tuple<std::string_view, std::string_view, std::uint32_t>;
using Occurrences = std::map<TrackKey, std::deque<Id>>;

TrackKey track_key(const TrackRef& track) { return {track.account, track.fid, track.subsong}; }

Id take_occurrence(Occurrences& occurrences, const TrackRef& track) {
    const auto found = occurrences.find(track_key(track));
    if (found == occurrences.end() || found->second.empty()) return 0;
    auto& ids = found->second;
    const Id id = ids.front();
    ids.pop_front();
    return id;
}

}  // namespace

std::vector<PlaylistProjection> Library::playlist_projection() const {
    const std::lock_guard lock(impl_->mutex);
    return read_projection(impl_->db.get()).lists;
}

bool Library::sync_playlist_projection(const std::vector<PlaylistProjection>& baseline,
    const std::vector<PlaylistProjection>& edited, std::vector<PlaylistProjection>* persisted) {
    std::unordered_map<Id, std::size_t> baseline_indexes;
    for (std::size_t i = 0; i < baseline.size(); ++i) {
        baseline_indexes.emplace(baseline[i].id, i);
    }
    std::unordered_set<Id> edited_ids;
    for (const auto& list : edited) {
        if (list.id == 0 || (list.id > 0 && !baseline_indexes.contains(list.id)) || list.name.empty() ||
            !edited_ids.insert(list.id).second) {
            throw std::invalid_argument("播放列表投影的标识或名称无效。");
        }
        check_text(list.name, 2048);
        for (const auto& track : list.tracks) check_ids(track.account, track.fid);
    }

    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    const auto current = read_projection(db);
    if (current.lists != baseline) return false;
    if (current.lists == edited) {
        tx.commit();
        if (persisted && persisted != &edited) *persisted = edited;
        return true;
    }

    // Match repeated copies in their original list before considering moves
    // between lists. Each SQLite row can be reused once.
    std::vector<std::vector<Id>> matched_entries(edited.size());
    std::unordered_set<Id> retained;
    for (std::size_t i = 0; i < edited.size(); ++i) {
        const auto& list = edited[i];
        auto& matches = matched_entries[i];
        matches.resize(list.tracks.size());
        const auto original = baseline_indexes.find(list.id);
        if (original == baseline_indexes.end()) continue;
        const auto old_index = original->second;
        const auto& old_tracks = baseline[old_index].tracks;
        Occurrences local;
        for (std::size_t j = 0; j < old_tracks.size(); ++j) {
            local[track_key(old_tracks[j])].push_back(current.entries[old_index][j]);
        }
        for (std::size_t j = 0; j < matches.size(); ++j) {
            if (const auto id = take_occurrence(local, list.tracks[j])) {
                matches[j] = id;
                retained.insert(id);
            }
        }
    }

    Occurrences remaining;
    for (std::size_t i = 0; i < baseline.size(); ++i) {
        const auto& tracks = baseline[i].tracks;
        for (std::size_t j = 0; j < tracks.size(); ++j) {
            const auto id = current.entries[i][j];
            if (!retained.contains(id)) remaining[track_key(tracks[j])].push_back(id);
        }
    }

    auto normalized = edited;
    Statement update_list(db, "UPDATE playlists SET name = ?1, rank = ?2 "
        "WHERE id = ?3 AND (name != ?1 OR rank != ?2)");
    Statement add_list(db, "INSERT INTO playlists(name, rank) VALUES (?1, ?2)");
    for (std::size_t i = 0; i < normalized.size(); ++i) {
        auto& list = normalized[i];
        if (list.id < 0) {
            add_list.bind(1, list.name);
            add_list.bind(2, static_cast<Id>(i));
            add_list.run();
            list.id = sqlite3_last_insert_rowid(db);
        } else {
            update_list.bind(1, list.name);
            update_list.bind(2, static_cast<Id>(i));
            update_list.bind(3, list.id);
            update_list.run();
        }
    }

    Statement insert_entry(db, "INSERT INTO entries(playlist_id, account, fid, subsong, rank) "
        "VALUES (?1, ?2, ?3, ?4, ?5)");
    Statement update_entry(db, "UPDATE entries SET playlist_id = ?1, rank = ?2 "
        "WHERE id = ?3 AND (playlist_id != ?1 OR rank != ?2)");
    for (std::size_t i = 0; i < normalized.size(); ++i) {
        const auto& list = normalized[i];
        for (std::size_t j = 0; j < list.tracks.size(); ++j) {
            const auto& track = list.tracks[j];
            auto id = matched_entries[i][j];
            if (id == 0) {
                id = take_occurrence(remaining, track);
                if (id) retained.insert(id);
            }
            if (id != 0) {
                update_entry.bind(1, list.id);
                update_entry.bind(2, static_cast<Id>(j));
                update_entry.bind(3, id);
                update_entry.run();
            } else {
                insert_entry.bind(1, list.id);
                insert_entry.bind(2, track.account);
                insert_entry.bind(3, track.fid);
                insert_entry.bind(4, track.subsong);
                insert_entry.bind(5, static_cast<Id>(j));
                insert_entry.run();
            }
        }
    }

    Statement clear_entry_selection(db,
        "UPDATE workspace SET entry_id = NULL, playback_position_ms = -1 WHERE entry_id = ?1");
    Statement remove_entry(db, "DELETE FROM entries WHERE id = ?1");
    for (const auto& entries : current.entries) {
        for (const auto id : entries) {
            if (retained.contains(id)) continue;
            clear_entry_selection.bind(1, id);
            clear_entry_selection.run();
            remove_entry.bind(1, id);
            remove_entry.run();
        }
    }
    Statement clear_list_selection(db, "UPDATE workspace SET playlist_id = NULL, entry_id = NULL, "
        "playback_position_ms = -1, scroll_row = -1 WHERE playlist_id = ?1");
    Statement remove_list(db, "DELETE FROM playlists WHERE id = ?1");
    for (const auto& list : baseline) {
        if (edited_ids.contains(list.id)) continue;
        clear_list_selection.bind(1, list.id);
        clear_list_selection.run();
        remove_list.bind(1, list.id);
        remove_list.run();
    }
    exec(db, R"SQL(
UPDATE workspace SET entry_id = NULL, playback_position_ms = -1
WHERE entry_id IS NOT NULL AND NOT EXISTS (SELECT 1 FROM entries e
        WHERE e.id = workspace.entry_id AND e.playlist_id = workspace.playlist_id)
)SQL");
    tx.commit();
    if (persisted) persisted->swap(normalized);
    return true;
}

void Library::upsert_sources(const std::vector<Source>& sources) {
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    library::upsert_sources(db, sources);
    tx.commit();
}

std::optional<Track> Library::find_track(std::string_view account, std::string_view fid) const {
    check_ids(account, fid);
    const std::lock_guard lock(impl_->mutex);
    const auto sql = std::string("SELECT ") + track_columns + "FROM tracks t WHERE t.account = ?1 AND t.fid = ?2";
    Statement stmt(impl_->db.get(), sql.c_str());
    stmt.bind(1, account);
    stmt.bind(2, fid);
    return stmt.row() ? std::optional<Track>(read_track(stmt)) : std::nullopt;
}

void Library::store_cue(const CueSheet& sheet) {
    validate_cue(sheet, true);
    std::vector<Source> sources{sheet.cue};
    sources.reserve(sheet.targets.size() + 1);
    for (const auto& target : sheet.targets) sources.push_back(target.source);

    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    library::upsert_sources(db, sources);
    const auto& path = sheet.cue.path;
    if (!current_source(db, sheet.cue))
        throw std::invalid_argument("读取分轨后，网盘上的 CUE 文件已更新。");
    bool same_mapping = false;
    {
        Statement check(db, "SELECT text FROM cue_sheets WHERE account = ?1 AND cue_fid = ?2");
        check.bind(1, path.account);
        check.bind(2, path.fid);
        same_mapping = check.row() && check.string(0) == sheet.text;
    }
    if (same_mapping) {
        Statement aliases(db, "SELECT basename, target_fid FROM cue_targets WHERE account=?1 AND cue_fid=?2");
        aliases.bind(1, path.account);
        aliases.bind(2, path.fid);
        std::size_t count = 0;
        while (aliases.row()) {
            const auto alias = aliases.string(0), target = aliases.string(1);
            if (std::none_of(sheet.targets.begin(), sheet.targets.end(), [&](const auto& file) {
                    return file.basename == alias && file.source.path.fid == target;
                })) {
                same_mapping = false;
                break;
            }
            ++count;
        }
        same_mapping = same_mapping && count == sheet.targets.size();
    }
    if (same_mapping) { tx.commit(); return; }
    for (const auto* sql : {"DELETE FROM scan_sources WHERE account=?1 AND fid=?2",
             "DELETE FROM cover_cache WHERE account=?1 AND fid=?2"}) {
        Statement cache(db, sql);
        cache.bind(1, path.account);
        cache.bind(2, path.fid);
        cache.run();
    }
    Statement clear(db, "DELETE FROM cue_sheets WHERE account = ?1 AND cue_fid = ?2");
    clear.bind(1, path.account);
    clear.bind(2, path.fid);
    clear.run();

    Statement insert(db, "INSERT INTO cue_sheets(account, cue_fid, text) VALUES (?1, ?2, ?3)");
    insert.bind(1, path.account);
    insert.bind(2, path.fid);
    insert.bind(3, sheet.text);
    insert.run();
    Statement target(db, R"SQL(
INSERT INTO cue_targets(account, cue_fid, basename, target_fid)
SELECT t.account, c.fid, ?3, t.fid FROM tracks c JOIN tracks t
ON t.account = c.account AND t.parent = c.parent
WHERE c.account = ?1 AND c.fid = ?2 AND t.fid = ?4
)SQL");
    for (const auto& item : sheet.targets) {
        target.bind(1, path.account);
        target.bind(2, path.fid);
        target.bind(3, item.basename);
        target.bind(4, item.source.path.fid);
        target.run();
        if (sqlite3_changes(db) != 1) throw std::invalid_argument("CUE 引用的音乐已移出该网盘目录。");
    }
    tx.commit();
}

std::optional<std::string> Library::cue_text(std::string_view account, std::string_view cue_fid) const {
    check_ids(account, cue_fid);
    const std::lock_guard lock(impl_->mutex);
    Statement stmt(impl_->db.get(), "SELECT text FROM cue_sheets WHERE account = ?1 AND cue_fid = ?2");
    stmt.bind(1, account);
    stmt.bind(2, cue_fid);
    return stmt.row() ? std::optional<std::string>(stmt.string(0)) : std::nullopt;
}

std::optional<Source> Library::cue_source(std::string_view account, std::string_view cue_fid,
    std::string_view basename) const {
    check_ids(account, cue_fid);
    if (!is_cue_alias(basename)) return std::nullopt;
    const std::lock_guard lock(impl_->mutex);
    Statement stmt(impl_->db.get(), R"SQL(
SELECT t.account, t.fid, t.filename, t.parent, t.size, t.modified
FROM cue_targets m JOIN tracks t ON t.account = m.account AND t.fid = m.target_fid
JOIN tracks c ON c.account = m.account AND c.fid = m.cue_fid
WHERE m.account = ?1 AND m.cue_fid = ?2 AND m.basename = ?3 AND t.parent = c.parent
)SQL");
    stmt.bind(1, account);
    stmt.bind(2, cue_fid);
    stmt.bind(3, basename);
    if (!stmt.row()) return std::nullopt;
    auto source = read_source(stmt);
    return same_extension(basename, source.path.name) ? std::optional<Source>(std::move(source)) : std::nullopt;
}

std::vector<Source> Library::cue_dependencies(const Source& cue) const {
    const std::lock_guard lock(impl_->mutex);
    Statement stmt(impl_->db.get(), R"SQL(
SELECT DISTINCT t.account, t.fid, t.filename, t.parent, t.size, t.modified
FROM cue_targets m JOIN tracks t ON t.account=m.account AND t.fid=m.target_fid
WHERE m.account=?1 AND m.cue_fid=?2 AND t.parent=?3 ORDER BY t.fid
)SQL");
    stmt.bind(1, cue.path.account);
    stmt.bind(2, cue.path.fid);
    stmt.bind(3, cue.parent);
    std::vector<Source> result;
    while (stmt.row()) result.push_back(read_source(stmt));
    return result;
}

CueRecovery Library::cue_recovery_candidates(Id playlist) const {
    std::unordered_set<std::string> present;
    {
        const std::lock_guard lock(impl_->mutex);
        require_playlist(impl_->db.get(), playlist);
        Statement entries(impl_->db.get(),
            "SELECT account, fid, subsong FROM entries WHERE playlist_id=?1");
        entries.bind(1, playlist);
        while (entries.row()) present.insert(entries.string(0) + "/" + entries.string(1) + "/" +
            std::to_string(entries.integer(2)));
    }
    std::vector<Source> cues;
    {
        const std::lock_guard lock(impl_->mutex);
        Statement rows(impl_->db.get(), R"SQL(
SELECT t.account,t.fid,t.filename,t.parent,t.size,t.modified
FROM cue_sheets c JOIN tracks t ON t.account=c.account AND t.fid=c.cue_fid
ORDER BY t.parent,t.filename,t.fid
)SQL");
        while (rows.row()) cues.push_back(read_source(rows));
    }
    CueRecovery result;
    std::unordered_set<std::string> queued;
    for (const auto& cue : cues) {
        const auto snapshot = scan_snapshot(cue);
        if (!snapshot || snapshot->dependencies.empty()) { ++result.stale_sheets; continue; }
        ++result.valid_sheets;
        for (const auto& song : snapshot->tracks) {
            if (song.subsong == 0) continue;
            const auto key = cue.path.account + "/" + cue.path.fid + "/" + std::to_string(song.subsong);
            if (!present.contains(key) && queued.insert(key).second)
                result.tracks.push_back({cue.path.account,cue.path.fid,song.subsong});
        }
    }
    return result;
}

void Library::set_metadata(std::string_view account, std::string_view fid, const Metadata& metadata) {
    check_ids(account, fid);
    for (const auto* value : {&metadata.title, &metadata.artist, &metadata.album, &metadata.category}) {
        check_text(*value, 16384);
    }
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Statement stmt(db,
        "UPDATE tracks SET title = ?3, artist = ?4, album = ?5, category = ?6 WHERE account = ?1 AND fid = ?2");
    stmt.bind(1, account);
    stmt.bind(2, fid);
    stmt.bind(3, metadata.title);
    stmt.bind(4, metadata.artist);
    stmt.bind(5, metadata.album);
    stmt.bind(6, metadata.category);
    stmt.run();
    if (sqlite3_changes(db) != 1) throw std::invalid_argument("云端音乐已不存在。");
}

static void write_tags(sqlite3* db, const TrackRef& track, const Metadata& metadata) {
    check_ids(track.account, track.fid);
    for (const auto* value : {&metadata.title, &metadata.artist, &metadata.album}) check_text(*value, 16384);
    if (track.subsong == 0) {
        Statement stmt(db, "UPDATE tracks SET title = ?3, artist = ?4, album = ?5 WHERE account = ?1 AND fid = ?2");
        stmt.bind(1, track.account);
        stmt.bind(2, track.fid);
        stmt.bind(3, metadata.title);
        stmt.bind(4, metadata.artist);
        stmt.bind(5, metadata.album);
        stmt.run();
        if (sqlite3_changes(db) != 1) throw std::invalid_argument("云端音乐已不存在。");
        return;
    }
    Statement stmt(db, R"SQL(
INSERT INTO subsong_tags(account, fid, subsong, title, artist, album) VALUES (?1, ?2, ?3, ?4, ?5, ?6)
ON CONFLICT(account, fid, subsong) DO UPDATE SET
    title = excluded.title, artist = excluded.artist, album = excluded.album
)SQL");
    stmt.bind(1, track.account);
    stmt.bind(2, track.fid);
    stmt.bind(3, track.subsong);
    stmt.bind(4, metadata.title);
    stmt.bind(5, metadata.artist);
    stmt.bind(6, metadata.album);
    stmt.run();
}

void Library::set_tags(const TrackRef& track, const Metadata& metadata) {
    const std::lock_guard lock(impl_->mutex);
    write_tags(impl_->db.get(), track, metadata);
}

bool Library::save_scan(const ScanSnapshot& scan) {
    const auto payload = encode_scan(scan);
    const auto& source = scan.source;
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    if (!current_source(db, source) ||
        !std::all_of(scan.dependencies.begin(), scan.dependencies.end(),
            [&](const Source& target) { return current_source(db, target); })) return false;
    Statement save(db, R"SQL(
INSERT INTO scan_sources(account, fid, size, modified, scanner, status, checked_at, payload)
VALUES (?1, ?2, ?3, ?4, 1, 'ok', ?5, ?6)
ON CONFLICT(account, fid) DO UPDATE SET size=excluded.size, modified=excluded.modified,
    scanner=excluded.scanner, status=excluded.status, checked_at=excluded.checked_at, payload=excluded.payload
)SQL");
    save.bind(1, source.path.account);
    save.bind(2, source.path.fid);
    save.bind(3, source.size);
    save.bind(4, source.modified);
    save.bind(5, clock_tick());
    save.bind(6, payload);
    save.run();
    for (const auto& track : scan.tracks) {
        Metadata summary;
        for (const auto& field : track.tags) {
            std::string name = field.name;
            std::transform(name.begin(), name.end(), name.begin(), [](char ch) {
                return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch;
            });
            if (name == "title") summary.title = field.values.front();
            if (name == "album") summary.album = field.values.front();
            if (name == "artist") {
                for (const auto& value : field.values) {
                    if (value.empty() || value.size() + summary.artist.size() + 2 > 16384) continue;
                    if (!summary.artist.empty()) summary.artist += "; ";
                    summary.artist += value;
                }
            }
        }
        write_tags(db, {source.path.account, source.path.fid, track.subsong}, summary);
    }
    trim_scan_cache(db);
    tx.commit();
    return true;
}

std::optional<ScanSnapshot> Library::scan_snapshot(const Source& source) const {
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Statement read(db, R"SQL(
SELECT payload FROM scan_sources
WHERE account=?1 AND fid=?2 AND size=?3 AND modified=?4 AND scanner=1 AND payload<>''
)SQL");
    read.bind(1, source.path.account);
    read.bind(2, source.path.fid);
    read.bind(3, source.size);
    read.bind(4, source.modified);
    if (!read.row() || !current_source(db, source)) return std::nullopt;
    try {
        auto scan = decode_scan(source, read.string(0));
        if (scan.source.parent != source.parent) return std::nullopt;
        for (const auto& target : scan.dependencies) {
            if (!current_source(db, target)) return std::nullopt;
        }
        return scan;
    } catch (const Json::exception&) {
        return std::nullopt;
    } catch (const std::invalid_argument&) {
        return std::nullopt;
    }
}

void Library::scan_failed(const Source& source, std::string_view category) {
    check_text(category, 64);
    if (category.empty()) throw std::invalid_argument("音乐扫描错误类型为空。");
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    if (!current_source(db, source)) return;
    Statement save(db, R"SQL(
INSERT INTO scan_sources(account, fid, size, modified, scanner, status, checked_at)
VALUES (?1, ?2, ?3, ?4, 1, ?5, ?6)
ON CONFLICT(account, fid) DO UPDATE SET size=excluded.size, modified=excluded.modified,
    scanner=excluded.scanner, status=excluded.status, checked_at=excluded.checked_at, payload=''
WHERE scan_sources.payload='' OR scan_sources.size<>excluded.size OR scan_sources.modified<>excluded.modified
)SQL");
    save.bind(1, source.path.account);
    save.bind(2, source.path.fid);
    save.bind(3, source.size);
    save.bind(4, source.modified);
    save.bind(5, category);
    save.bind(6, clock_tick());
    save.run();
    trim_scan_cache(db);
    tx.commit();
}

bool Library::save_cover(const Source& source, const CoverAsset& cover) {
    if (!valid_cover(cover)) return false;
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    if (!current_source(db, source)) return false;
    Statement save(db, R"SQL(
INSERT INTO cover_cache(account, fid, size, modified, mime, bytes, touched)
VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)
ON CONFLICT(account, fid) DO UPDATE SET size=excluded.size, modified=excluded.modified,
    mime=excluded.mime, bytes=excluded.bytes, touched=excluded.touched
)SQL");
    save.bind(1, source.path.account);
    save.bind(2, source.path.fid);
    save.bind(3, source.size);
    save.bind(4, source.modified);
    save.bind(5, cover.mime);
    save.blob(6, cover.bytes);
    save.bind(7, clock_tick());
    save.run();
    trim_cover_cache(db);
    tx.commit();
    return true;
}

std::optional<CoverAsset> Library::cover(const Source& source) const {
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Statement read(db, "SELECT mime, bytes FROM cover_cache WHERE account=?1 AND fid=?2 AND size=?3 AND modified=?4");
    read.bind(1, source.path.account);
    read.bind(2, source.path.fid);
    read.bind(3, source.size);
    read.bind(4, source.modified);
    if (!read.row() || !current_source(db, source)) return std::nullopt;
    CoverAsset result{read.string(0), read.blob(1)};
    if (!valid_cover(result)) return std::nullopt;
    return result;
}

struct ArtworkCache::Impl {
    explicit Impl(const std::filesystem::path& path) {
        sqlite3* connection{};
        const auto rc = sqlite3_open_v2(sqlite_path(path).c_str(), &connection,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
        db.reset(connection);
        check_sql(rc);
        check_sql(sqlite3_busy_timeout(connection, 2000));
        exec(connection, R"SQL(
CREATE TABLE IF NOT EXISTS images(
    account TEXT NOT NULL,id TEXT NOT NULL,size INTEGER NOT NULL,
    modified INTEGER NOT NULL,data BLOB NOT NULL,touched INTEGER NOT NULL,
    PRIMARY KEY(account,id)
) STRICT, WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS matches(
    account TEXT NOT NULL,dir TEXT NOT NULL,album TEXT NOT NULL,
    image TEXT NOT NULL,size INTEGER NOT NULL,modified INTEGER NOT NULL,checked INTEGER NOT NULL,
    PRIMARY KEY(account,dir,album)
) STRICT, WITHOUT ROWID;
CREATE INDEX IF NOT EXISTS match_recency ON matches(checked DESC);
CREATE TABLE IF NOT EXISTS folders(
    account TEXT NOT NULL,id TEXT NOT NULL,parent TEXT NOT NULL,name TEXT NOT NULL,touched INTEGER NOT NULL,
    PRIMARY KEY(account,id)
) STRICT, WITHOUT ROWID;
CREATE INDEX IF NOT EXISTS folder_recency ON folders(touched DESC);
)SQL");
    }
    std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> db{nullptr, sqlite3_close_v2};
    std::mutex mutex;
};

ArtworkCache::ArtworkCache(const std::filesystem::path& path) : impl_(std::make_unique<Impl>(path)) {}
ArtworkCache::~ArtworkCache() = default;

ArtLookup ArtworkCache::find(const ArtKey& key) const {
    const std::lock_guard lock(impl_->mutex);
    Statement read(impl_->db.get(), R"SQL(
SELECT m.image,m.checked,i.data FROM matches m LEFT JOIN images i
  ON i.account=m.account AND i.id=m.image AND i.size=m.size AND i.modified=m.modified
WHERE m.account=?1 AND m.dir=?2 AND m.album=?3
)SQL");
    read.bind(1, key.account);
    read.bind(2, key.directory);
    read.bind(3, key.album);
    if (!read.row()) return {};
    const bool missing = read.string(0).empty();
    auto bytes = read.blob(2);
    const auto ttl = std::chrono::duration_cast<std::chrono::microseconds>(
        missing ? std::chrono::hours(12) : std::chrono::hours(24 * 7)).count();
    const auto age = clock_tick() - read.integer(1);
    const auto fresh = (missing || !bytes.empty()) && age >= 0 && age < ttl;
    return {std::move(bytes), fresh};
}

std::vector<std::uint8_t> ArtworkCache::find_image(std::string_view account, const ArtFile& image) const {
    const std::lock_guard lock(impl_->mutex);
    Statement read(impl_->db.get(), "SELECT data FROM images WHERE account=?1 AND id=?2 AND size=?3 AND modified=?4");
    read.bind(1, account);
    read.bind(2, image.id);
    read.bind(3, image.size);
    read.bind(4, image.modified);
    return read.row() ? read.blob(0) : std::vector<std::uint8_t>{};
}

void ArtworkCache::save(const ArtKey& key, const ArtFile& image, const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() > max_cover_bytes || (!image.id.empty() && (image.size <= 0 || bytes.empty())))
        throw std::invalid_argument("无效的外置封面。");
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->db.get();
    const auto now = clock_tick();
    Transaction tx(db);
    if (!image.id.empty()) {
        Statement put(db, R"SQL(
INSERT INTO images(account,id,size,modified,data,touched) VALUES(?1,?2,?3,?4,?5,?6)
ON CONFLICT(account,id) DO UPDATE SET size=excluded.size,modified=excluded.modified,
    data=excluded.data,touched=excluded.touched
WHERE images.size<>excluded.size OR images.modified<>excluded.modified OR images.data<>excluded.data
)SQL");
        put.bind(1, key.account);
        put.bind(2, image.id);
        put.bind(3, image.size);
        put.bind(4, image.modified);
        put.blob(5, bytes);
        put.bind(6, now);
        put.run();
        if (sqlite3_changes(db)) exec(db, R"SQL(
DELETE FROM images WHERE (account,id) IN (
    SELECT account,id FROM (
        SELECT account,id,sum(length(data)) OVER(ORDER BY touched DESC,account,id) AS total FROM images
    ) WHERE total>67108864
);
)SQL");
    }
    Statement match(db, R"SQL(
INSERT INTO matches(account,dir,album,image,size,modified,checked) VALUES(?1,?2,?3,?4,?5,?6,?7)
ON CONFLICT(account,dir,album) DO UPDATE SET image=excluded.image,size=excluded.size,
    modified=excluded.modified,checked=excluded.checked
)SQL");
    match.bind(1, key.account);
    match.bind(2, key.directory);
    match.bind(3, key.album);
    match.bind(4, image.id);
    match.bind(5, image.size);
    match.bind(6, image.modified);
    match.bind(7, now);
    match.run();
    exec(db, "DELETE FROM matches WHERE (account,dir,album) IN "
        "(SELECT account,dir,album FROM matches ORDER BY checked DESC LIMIT -1 OFFSET 32768)");
    tx.commit();
}

void ArtworkCache::observe(std::string_view account, std::string_view parent, const std::vector<ArtFolder>& folders) {
    if (folders.empty()) return;
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->db.get();
    Transaction tx(db);
    Statement put(db, R"SQL(
INSERT INTO folders(account,id,parent,name,touched) VALUES(?1,?2,?3,?4,?5)
ON CONFLICT(account,id) DO UPDATE SET parent=excluded.parent,name=excluded.name,touched=excluded.touched
)SQL");
    const auto now = clock_tick();
    for (const auto& folder : folders) {
        put.bind(1, account);
        put.bind(2, folder.id);
        put.bind(3, parent);
        put.bind(4, folder.name);
        put.bind(5, now);
        put.run();
    }
    exec(db, "DELETE FROM folders WHERE (account,id) IN "
        "(SELECT account,id FROM folders ORDER BY touched DESC LIMIT -1 OFFSET 16384)");
    tx.commit();
}

std::optional<ArtFolder> ArtworkCache::folder(std::string_view account, std::string_view id) const {
    const std::lock_guard lock(impl_->mutex);
    Statement read(impl_->db.get(), "SELECT name,parent FROM folders WHERE account=?1 AND id=?2");
    read.bind(1, account);
    read.bind(2, id);
    if (!read.row()) return {};
    return ArtFolder{std::string(id), read.string(0), read.string(1)};
}

void Library::set_favorite(std::string_view account, std::string_view fid, bool favorite) {
    check_ids(account, fid);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Statement stmt(db, "UPDATE tracks SET favorite = ?3 WHERE account = ?1 AND fid = ?2");
    stmt.bind(1, account);
    stmt.bind(2, fid);
    stmt.bind(3, favorite);
    stmt.run();
    if (sqlite3_changes(db) != 1) throw std::invalid_argument("云端音乐已不存在。");
}

unsigned Library::rating(const TrackRef& track) const {
    check_ids(track.account, track.fid);
    const std::lock_guard lock(impl_->mutex);
    Statement stmt(impl_->db.get(), "SELECT stars FROM track_ratings "
        "WHERE account = ?1 AND fid = ?2 AND subsong = ?3");
    stmt.bind(1, track.account);
    stmt.bind(2, track.fid);
    stmt.bind(3, track.subsong);
    return stmt.row() ? static_cast<unsigned>(stmt.integer(0)) : 0;
}

void Library::set_rating(const TrackRef& track, unsigned stars) {
    check_ids(track.account, track.fid);
    if (stars > 5) throw std::invalid_argument("评分只能在零到五星之间。");
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    if (stars == 0) {
        Statement stmt(db, "DELETE FROM track_ratings WHERE account = ?1 AND fid = ?2 AND subsong = ?3");
        stmt.bind(1, track.account);
        stmt.bind(2, track.fid);
        stmt.bind(3, track.subsong);
        stmt.run();
        return;
    }
    Statement stmt(db, R"SQL(
INSERT INTO track_ratings(account, fid, subsong, stars) VALUES (?1, ?2, ?3, ?4)
ON CONFLICT(account, fid, subsong) DO UPDATE SET stars = excluded.stars
)SQL");
    stmt.bind(1, track.account);
    stmt.bind(2, track.fid);
    stmt.bind(3, track.subsong);
    stmt.bind(4, static_cast<Id>(stars));
    stmt.run();
}

void Library::set_category(std::string_view account, std::string_view fid, std::string_view category) {
    check_ids(account, fid);
    check_text(category, 16384);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Statement stmt(db, "UPDATE tracks SET category = ?3 WHERE account = ?1 AND fid = ?2");
    stmt.bind(1, account);
    stmt.bind(2, fid);
    stmt.bind(3, category);
    stmt.run();
    if (sqlite3_changes(db) != 1) throw std::invalid_argument("云端音乐已不存在。");
}

std::vector<Track> Library::search(std::string_view query, bool favorites_only) const {
    check_text(query, 4096);
    const std::lock_guard lock(impl_->mutex);
    const auto sql = std::string("SELECT ") + track_columns + R"SQL(
FROM tracks t WHERE (?2 = 0 OR t.favorite = 1) AND (
    ?1 = '' OR instr(lower(t.filename), lower(?1)) > 0 OR instr(lower(t.title), lower(?1)) > 0
    OR instr(lower(t.artist), lower(?1)) > 0 OR instr(lower(t.album), lower(?1)) > 0
    OR instr(lower(t.category), lower(?1)) > 0
) ORDER BY coalesce(nullif(t.title, ''), t.filename) COLLATE NOCASE, t.account, t.fid
)SQL";
    Statement stmt(impl_->db.get(), sql.c_str());
    stmt.bind(1, query);
    stmt.bind(2, favorites_only);
    std::vector<Track> result;
    while (stmt.row()) result.push_back(read_track(stmt));
    return result;
}

void Library::record_play(const TrackRef& track) {
    check_ids(track.account, track.fid);
    const std::lock_guard lock(impl_->mutex);
    Statement stmt(impl_->db.get(),
        "INSERT INTO play_history(account, fid, subsong, played_at) VALUES (?1, ?2, ?3, unixepoch())");
    stmt.bind(1, track.account);
    stmt.bind(2, track.fid);
    stmt.bind(3, track.subsong);
    stmt.run();
}

std::vector<HistoryEntry> Library::history(std::size_t limit) const {
    if (limit > static_cast<std::uint64_t>(std::numeric_limits<Id>::max())) {
        throw std::invalid_argument("播放历史条数过大。");
    }
    const std::lock_guard lock(impl_->mutex);
    const auto sql = std::string("SELECT h.subsong, h.played_at, ") + subsong_track_columns +
        "FROM play_history h JOIN tracks t USING(account, fid) LEFT JOIN subsong_tags s "
        "ON s.account = h.account AND s.fid = h.fid AND s.subsong = h.subsong "
        "ORDER BY h.id DESC LIMIT ?1";
    Statement stmt(impl_->db.get(), sql.c_str());
    stmt.bind(1, static_cast<Id>(limit));
    std::vector<HistoryEntry> result;
    while (stmt.row()) {
        result.push_back({read_track(stmt, 2), static_cast<std::uint32_t>(stmt.integer(0)), stmt.integer(1)});
    }
    return result;
}

State Library::state() const {
    const std::lock_guard lock(impl_->mutex);
    Statement stmt(impl_->db.get(),
        "SELECT cloud_workspace, playlist_id, entry_id, cache_mib, playback_position_ms, scroll_row FROM workspace");
    if (!stmt.row()) database_error(SQLITE_CORRUPT);
    return {stmt.integer(0) != 0, stmt.integer(1), stmt.integer(2), static_cast<std::uint32_t>(stmt.integer(3)),
        stmt.integer(4), stmt.integer(5)};
}

void Library::save_state(const State& state) {
    if (state.cache_mib > max_cache_mib || state.playback_position_ms < -1 || state.scroll_row < -1) {
        throw std::invalid_argument("无效的云端工作区设置。");
    }
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction tx(db);
    if (state.entry_id != 0) {
        Statement entry(db, "SELECT 1 FROM entries WHERE id = ?1 AND playlist_id = ?2");
        entry.bind(1, state.entry_id);
        entry.bind(2, state.playlist_id);
        if (!entry.row()) throw std::invalid_argument("选中的歌曲不在该云端播放列表中。");
    }
    Statement stmt(db, R"SQL(
UPDATE workspace SET cloud_workspace = ?1, playlist_id = ?2, entry_id = ?3, cache_mib = ?4,
    playback_position_ms = ?5, scroll_row = ?6 WHERE id = 1
)SQL");
    stmt.bind(1, state.cloud_workspace);
    stmt.bind_optional_id(2, state.playlist_id);
    stmt.bind_optional_id(3, state.entry_id);
    stmt.bind(4, state.cache_mib);
    stmt.bind(5, state.playback_position_ms);
    stmt.bind(6, state.scroll_row);
    stmt.run();
    if (sqlite3_changes(db) != 1) database_error(SQLITE_CORRUPT);
    tx.commit();
}

void Library::backup(const std::filesystem::path& path) const {
    if (path.empty() || std::filesystem::exists(path)) {
        throw std::invalid_argument("请选择一个尚未存在的备份文件。");
    }
    const std::lock_guard lock(impl_->mutex);
    Statement stmt(impl_->db.get(), "VACUUM INTO ?1");
    stmt.bind(1, sqlite_path(std::filesystem::absolute(path)));
    stmt.run();
}

void Library::restore(const std::filesystem::path& path) {
    if (!std::filesystem::is_regular_file(path)) throw std::invalid_argument("找不到夸克工作区备份文件。");
    const auto absolute = sqlite_path(std::filesystem::absolute(path).lexically_normal());
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    {
        Statement attach(db, "ATTACH DATABASE ?1 AS imported");
        const char* prefix = absolute.compare(0, 2, "//") == 0 ? "file://" : "file:";
        attach.bind(1, prefix + escape_uri(absolute, true) + "?mode=ro");
        attach.run();
    }
    try {
        Transaction tx(db);
        const auto version = single_integer(db, "PRAGMA imported.user_version");
        if (single_integer(db, "PRAGMA imported.application_id") != application_id ||
            (version < 1 || version > schema_version) ||
            single_integer(db, "SELECT count(*) FROM imported.sqlite_schema WHERE type = 'table' AND "
                "name IN ('tracks', 'playlists', 'entries', 'play_history', 'workspace')") != 5 ||
            single_integer(db, "SELECT count(*) FROM imported.workspace WHERE id = 1") != 1 ||
            single_integer(db, "SELECT count(*) FROM imported.workspace w WHERE w.entry_id IS NOT NULL AND "
                "NOT EXISTS (SELECT 1 FROM imported.entries e WHERE e.id = w.entry_id AND e.playlist_id = w.playlist_id)") != 0) {
            throw std::invalid_argument("夸克工作区备份格式无效。");
        }
        {
            Statement check(db, "PRAGMA imported.quick_check");
            if (!check.row() || check.string(0) != "ok" || check.row()) {
                throw std::invalid_argument("夸克工作区备份已损坏。");
            }
        }
        exec(db, R"SQL(
DELETE FROM workspace;
DELETE FROM play_history;
DELETE FROM entries;
DELETE FROM playlists;
DELETE FROM subsong_tags;
DELETE FROM cue_sheets;
DELETE FROM track_ratings;
DELETE FROM tracks;
INSERT INTO tracks(account, fid, filename, parent, size, modified, title, artist, album, category, favorite)
    SELECT account, fid, filename, parent, size, modified, title, artist, album, category, favorite FROM imported.tracks;
INSERT INTO playlists(id, name, rank) SELECT id, name, rank FROM imported.playlists;
INSERT INTO entries(id, playlist_id, account, fid, subsong, rank)
    SELECT id, playlist_id, account, fid, subsong, rank FROM imported.entries;
INSERT INTO play_history(id, account, fid, subsong, played_at)
    SELECT id, account, fid, subsong, played_at FROM imported.play_history;
INSERT INTO workspace(id, cloud_workspace, playlist_id, entry_id, cache_mib, playback_position_ms, scroll_row)
    SELECT id, cloud_workspace, playlist_id, entry_id, cache_mib, playback_position_ms, scroll_row
    FROM imported.workspace;
)SQL");
        if (version >= 2) {
            exec(db, R"SQL(
INSERT INTO subsong_tags(account, fid, subsong, title, artist, album)
    SELECT account, fid, subsong, title, artist, album FROM imported.subsong_tags;
UPDATE entries SET subsong_expanded = (SELECT subsong_expanded FROM imported.entries WHERE id = entries.id);
)SQL");
        }
        if (version >= 3) {
            exec(db, R"SQL(
INSERT INTO cue_sheets(account, cue_fid, text)
    SELECT account, cue_fid, text FROM imported.cue_sheets;
INSERT INTO cue_targets(account, cue_fid, basename, target_fid)
    SELECT account, cue_fid, basename, target_fid FROM imported.cue_targets;
)SQL");
            verify_cue_database(db);
        }
        if (version >= 4) {
            exec(db, R"SQL(
INSERT INTO track_ratings(account, fid, subsong, stars)
    SELECT account, fid, subsong, stars FROM imported.track_ratings;
)SQL");
        }
        if (version >= 5) {
            exec(db, R"SQL(
INSERT INTO scan_sources(account, fid, size, modified, scanner, status, checked_at, payload)
    SELECT account, fid, size, modified, scanner, status, checked_at, payload FROM imported.scan_sources;
INSERT INTO cover_cache(account, fid, size, modified, mime, bytes, touched)
    SELECT account, fid, size, modified, mime, bytes, touched FROM imported.cover_cache;
)SQL");
            Statement scans(db, "SELECT t.account, t.fid, t.filename, t.parent, s.size, s.modified, "
                "s.status, s.payload FROM scan_sources s JOIN tracks t ON t.account=s.account AND t.fid=s.fid");
            while (scans.row()) {
                check_text(scans.string(6), 64);
                const auto payload = scans.string(7);
                if (!payload.empty()) {
                    if (payload.size() > max_scan_bytes) throw std::invalid_argument("扫描备份记录超限。");
                    try {
                        decode_scan(read_source(scans), payload);
                    } catch (const Json::exception&) {
                        throw std::invalid_argument("备份的音乐扫描记录无效。");
                    }
                }
            }
            Statement images(db, "SELECT mime, bytes FROM cover_cache");
            while (images.row()) {
                if (!valid_cover({images.string(0), images.blob(1)}))
                    throw std::invalid_argument("备份封面格式无效。");
            }
            trim_scan_cache(db);
            trim_cover_cache(db);
        }
        tx.commit();
    } catch (...) {
        sqlite3_exec(db, "DETACH DATABASE imported", nullptr, nullptr, nullptr);
        throw;
    }
    exec(db, "DETACH DATABASE imported");
}

}  // namespace foo_quark::library
