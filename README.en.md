# foo_quark

**foo_quark** is a native foobar2000 component for Quark Drive. It plays original cloud files through stable quark:// locations, HTTP Range reads and host decoder components. Quark playlists and metadata are maintained in a separate SQLite library.

## Highlights

- Direct cloud playback without audio transcoding by foo_quark.
- DPAPI-protected Quark credentials. Credentials and signed download URLs are excluded from logs.
- Persistent cloud playlists, ordering, local ratings, favorites, history, and CUE mappings.
- A native Quark browser with folder navigation, multi-selection, folder imports and playlist-row drag-and-drop in supported foobox profiles.
- Host-based metadata and artwork reads, bounded process-memory audio cache, and visual resident byte ranges.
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

1. Download the versioned foo_quark .fb2k-component from the GitHub Release.
2. Install it with foobar2000's component manager and restart foobar2000.
3. In Default UI Layout Editing Mode, add the **Quark Drive Browser** UI element.
4. Open View → Music Source → Browse Quark Drive, enter your own Quark cookie in account settings, and verify the login.

The component package does not contain foobar2000, a foobox theme, JSplitter, codecs, or other third-party component binaries.

## Optional foobox integration

Create a full backup of a closed player profile first. Install Node.js, close foobar2000, then run the adapter installer from the repository root:

    .\scripts\install-foobox.ps1 -Profile "$env:APPDATA\foobar2000-v2"

The installer checks installed foobox script hashes and stops on an unrecognized revision. It patches the existing playlist manager, playlist view, cover/info view, splitter and seek bar. It does not install or replace foobox, JSplitter, Spider Monkey Panel, the player or decoders. Rollback instructions are in docs/ROLLBACK.md.

## Usage

1. Enter a Quark cookie in account settings. The component stores it in the current profile using Windows DPAPI.
2. Browse cloud folders, select files or folders, and add them to a selected Quark playlist. In supported foobox layouts, selections can be dragged to a visible playlist row.
3. Manage cloud playlist names, order, track order and search in the host UI. Removing a playlist entry never deletes the cloud file.
4. Tags and artwork are read using installed host services. foo_quark does not write tags into remote audio files.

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

Read docs/KNOWN_LIMITATIONS.en.md and docs/TEST_REPORT.md. Representative tests use foobar2000 2.25.8 x64 and synthetic HTTP responses. CBR/VBR MP3, M4A/AAC, FLAC, 352.8 kHz PCM WAV and limited external CUE cases are covered. This does not establish compatibility with every decoder, DSP, output device, SACD image, network condition or foobar2000 release.

## Disclaimer

foo_quark is an independent community component. It is not affiliated with, endorsed by or supported by foobar2000 or Quark. Users must supply lawful account credentials and comply with Quark's terms, access controls and applicable copyright law.
