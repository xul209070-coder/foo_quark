# foo_quark

**v0.4.6-beta** · Windows x64 · [Downloads and release notes](https://github.com/xul209070-coder/foo_quark/releases/tag/v0.4.6-beta) · [中文](README.md) · [Changelog](CHANGELOG.md)

**foo_quark** is a native foobar2000 component for Quark Drive. It plays original cloud files through stable quark:// locations, HTTP Range reads and host decoder components. Quark playlists and metadata are maintained in a separate SQLite library.

## Highlights

- Direct cloud playback without audio transcoding by foo_quark.
- DPAPI-protected Quark credentials. Credentials and signed download URLs are excluded from logs.
- Persistent cloud playlists, ordering, local ratings, favorites, history, and CUE mappings.
- A native Quark browser with folder navigation, multi-selection, folder imports and playlist-row drag-and-drop in supported foobox profiles.
- Host-based metadata and artwork reads, bounded process-memory audio cache, and visual resident byte ranges.
- External CUE subsongs, incremental import recovery, folder artwork scans, and repair of damaged catalog tags using confirmed filenames and directory names.
- Opt-in concurrent Range downloads with a shared playback and prefetch cache, next-track prefetch, and recovery from stalled ranges.
- No running AList, WebDAV mount, mpv process, or always-on helper process is required.

## Screenshots

These screenshots use synthetic files in a portable foobar2000 test profile.

![Light foobox palette](assets/foobox-light.png)

![Dark foobox palette](assets/foobox-dark.png)

![Cover-derived foobox palette](assets/foobox-album-palette.png)

## Requirements

- Windows x64.
- foobar2000 **2.25.8 x64**. Other versions have not been release-tested.
- Installed host decoder components for the formats you use.
- Optional foobox adapter: a foobox installation whose upstream JavaScript source files match the installer's pinned SHA-256 hashes, JSplitter, and Node.js.

## Native component installation

1. Download `foo_quark-v0.4.6-beta.fb2k-component`. For an existing foobox integration, use the update procedure below to upgrade the component and the scripts together.
2. Install it with foobar2000's component manager and restart foobar2000.
3. In Default UI Layout Editing Mode, add the **Quark Drive Browser** UI element.
4. Open View → Music Source → Browse Quark Drive, enter your own Quark cookie in account settings, and verify the login.

The component package does not contain foobar2000, a foobox theme, JSplitter, codecs, or other third-party component binaries.

## Optional foobox integration

Use a supported foobox installation with JSplitter, PowerShell 7.4+, and Node.js 24. Download and unpack the matching `foo_quark-v0.4.6-beta-foobox.zip`. Use 7-Zip to extract `x64/foo_quark.dll` from the component package. Close foobar2000, then run this command from the adapter archive root with the actual extracted DLL path.

    .\scripts\install-foobox.ps1 -Profile "$env:APPDATA\foobar2000-v2" -Dll "<extracted folder>\x64\foo_quark.dll"

For a portable player, back up its profile and pass its actual profile directory. The installer creates a verified full backup for the main profile. It checks foobox script hashes before patching the playlist manager, playlist view, cover/info view, splitters, and seek bar. Use the same command for an existing integration so the DLL and scripts update under one installation receipt. [Rollback instructions](docs/ROLLBACK.md)

## Usage

1. Enter a Quark cookie in account settings. The component stores it in the current profile using Windows DPAPI.
2. Browse cloud folders, select files or folders, and add them to a selected Quark playlist. In supported foobox layouts, selections can be dragged to a visible playlist row.
3. Manage cloud playlist names, order, track order and search in the host UI. Removing a playlist entry never deletes the cloud file.
4. Tags and artwork are read using installed host services. foo_quark does not write tags into remote audio files.
5. In a Quark playlist, the context menu offers missing artwork scans, artwork refresh, and Chinese tag repair. Repair uses filename and folder text where available and preserves valid tags and playlist order.

## Architecture

- src/quark/ implements the Quark HTTP client, credential storage, URL signing and renewal, Range transport and bounded retry behavior.
- src/quark_filesystem.cpp exposes stable quark:// resources as finite, seekable foobar2000 file objects.
- src/library/ stores cloud library state in SQLite. Schema upgrades take a verified snapshot before transactional changes.
- src/metadata*.cpp uses host input and album-art services. src/audio_cache.cpp stores bounded process-memory blocks.
- foobox/ contains optional adapters and source-patching scripts.

Pinned foobar2000 SDK, SQLite and nlohmann/json build inputs are obtained by scripts/setup-dev.ps1. They are not vendored. License findings and redistribution scope are documented in THIRD_PARTY_NOTICES.md.

## Build and tests

Install Visual Studio 2022 C++ x64 tools, Windows SDK, CMake 3.24+, Ninja, 7-Zip, Node.js 24 and Python 3.11+. From an x64 Native Tools shell run:

    .\scripts\build.ps1 -Test
    node .\tests\foobox_manager_test.cjs
    node .\tests\foobox_playlist_test.cjs
    node .\tests\foobox_cache_test.cjs
    node .\tests\foobox_browser_dock_test.cjs

The setup script prefers 7-Zip from PATH or its standard Windows installation directory to extract the checksum-verified SDK. The portable-player integration test additionally uses FFmpeg and downloads the official foobar2000 portable payload at test time.

## Verified scope and limitations

Tests cover foobar2000 2.25.8 x64 with representative CBR/VBR MP3, M4A/AAC, FLAC, 352.8 kHz PCM WAV, and external CUE fixtures. The foobox audit includes large-catalog metadata repairs and a native splitter stress test at 150% display scaling. The other documented scaling levels were exercised in script tests. Remote lyric matching, SACD ISO, physical DSD output, peak-hour CDN conditions, cross-monitor DPI changes, and layout performance during a full cold import remain unverified for this release. [Known limitations](docs/KNOWN_LIMITATIONS.en.md) · [Test report](docs/TEST_REPORT.md)

## Disclaimer

foo_quark is an independent community component. It is not affiliated with, endorsed by or supported by foobar2000 or Quark. Users must supply lawful account credentials and comply with Quark's terms, access controls and applicable copyright law.
