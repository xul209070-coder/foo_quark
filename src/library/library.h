#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace foo_quark::library {

struct TrackPath {
    std::string account;
    std::string fid;
    std::string name;
};

bool is_music_filename(std::string_view name);
bool is_iso_filename(std::string_view name);
bool is_cue_alias(std::string_view basename);
std::string make_track_uri(const TrackPath& path);
std::optional<TrackPath> parse_track_uri(std::string_view uri);

struct Source {
    TrackPath path;
    std::string parent;
    std::int64_t size = 0;
    std::int64_t modified = 0;
};

struct CueTarget {
    std::string basename;
    Source source;
};

struct CueSheet {
    Source cue;
    std::string text;
    std::vector<CueTarget> targets;
};

struct Metadata {
    std::string title;
    std::string artist;
    std::string album;
    std::string category;
};

struct Track {
    Source source;
    Metadata metadata;
    bool favorite = false;
};

struct TrackRef {
    std::string account;
    std::string fid;
    std::uint32_t subsong = 0;
    bool operator==(const TrackRef&) const = default;
};

using Id = std::int64_t;

struct Playlist {
    Id id = 0;
    std::string name;
};

struct PlaylistEntry {
    Id id = 0;
    Track track;
    std::uint32_t subsong = 0;
};

struct PlaylistProjection {
    Id id = 0;
    std::string name;
    std::vector<TrackRef> tracks;
    bool operator==(const PlaylistProjection&) const = default;
};

struct HistoryEntry {
    Track track;
    std::uint32_t subsong = 0;
    std::int64_t played_at = 0;
};

struct State {
    bool cloud_workspace = false;
    Id playlist_id = 0;
    Id entry_id = 0;
    std::uint32_t cache_mib = 512;
    std::int64_t playback_position_ms = -1;
    std::int64_t scroll_row = -1;
};

struct MetadataField {
    std::string name;
    std::vector<std::string> values;
    bool operator==(const MetadataField&) const = default;
};

struct ScannedTrack {
    std::uint32_t subsong = 0;
    double duration = 0;
    std::vector<MetadataField> tags;
    std::vector<MetadataField> info;
    // SDK ReplayGain values are serialized as metadata fields in tags.
    bool operator==(const ScannedTrack&) const = default;
};

struct ScanSnapshot {
    Source source;
    std::vector<Source> dependencies;
    std::vector<ScannedTrack> tracks;
};

struct CoverAsset {
    std::string mime;
    std::vector<std::uint8_t> bytes;
};

struct CueRecovery {
    std::vector<TrackRef> tracks;
    std::size_t valid_sheets = 0;
    std::size_t stale_sheets = 0;
};

class Library {
public:
    explicit Library(const std::filesystem::path& path);
    ~Library();
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;

    std::vector<Playlist> playlists() const;
    Id create_playlist(std::string_view name);
    void rename_playlist(Id id, std::string_view name);
    void remove_playlist(Id id);
    void move_playlist(Id id, std::size_t index);

    std::vector<PlaylistEntry> playlist_entries(Id playlist) const;
    std::vector<Id> add_tracks(Id playlist, const std::vector<Source>& tracks);
    std::vector<Id> add_entries(Id playlist, const std::vector<TrackRef>& tracks);
    void replace_imported_subsongs(Id playlist, Id entry, const std::vector<TrackRef>& tracks);
    void remove_entries(Id playlist, const std::vector<Id>& entries);
    void move_entry(Id playlist, Id entry, std::size_t index);
    void move_entries(Id from, Id to, const std::vector<Id>& entries);
    std::vector<PlaylistProjection> playlist_projection() const;
    // A negative edited ID represents a new playlist. On success, persisted receives assigned IDs.
    // Returns false if the persisted playlist snapshot no longer matches baseline.
    bool sync_playlist_projection(const std::vector<PlaylistProjection>& baseline,
        const std::vector<PlaylistProjection>& edited, std::vector<PlaylistProjection>* persisted = nullptr);

    void upsert_sources(const std::vector<Source>& sources);
    std::optional<Track> find_track(std::string_view account, std::string_view fid) const;
    void store_cue(const CueSheet& sheet);
    std::optional<std::string> cue_text(std::string_view account, std::string_view cue_fid) const;
    std::optional<Source> cue_source(std::string_view account, std::string_view cue_fid,
        std::string_view basename) const;
    std::vector<Source> cue_dependencies(const Source& cue) const;
    CueRecovery cue_recovery_candidates(Id playlist) const;
    void set_metadata(std::string_view account, std::string_view fid, const Metadata& metadata);
    void set_tags(const TrackRef& track, const Metadata& metadata);
    bool save_scan(const ScanSnapshot& snapshot);
    std::optional<ScanSnapshot> scan_snapshot(const Source& source) const;
    void scan_failed(const Source& source, std::string_view category);
    bool save_cover(const Source& source, const CoverAsset& cover);
    std::optional<CoverAsset> cover(const Source& source) const;
    void set_category(std::string_view account, std::string_view fid, std::string_view category);
    void set_favorite(std::string_view account, std::string_view fid, bool favorite);
    unsigned rating(const TrackRef& track) const;
    void set_rating(const TrackRef& track, unsigned stars);
    std::vector<Track> search(std::string_view query, bool favorites_only = false) const;

    void record_play(const TrackRef& track);
    std::vector<HistoryEntry> history(std::size_t limit) const;
    State state() const;
    void save_state(const State& state);

    // Backup creates a new SQLite file. Restore replaces this library atomically.
    void backup(const std::filesystem::path& path) const;
    void restore(const std::filesystem::path& path);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace foo_quark::library
