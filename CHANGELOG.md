# Changelog

## v0.4.6-beta

- Repair irreversibly saved question-mark labels from the verified Quark filename and directory without rewriting playlist identities.
- Follow actual JSplitter HWND sizing from the single manager splitter and constrain vertical child panes.
- Add regression coverage for container split boundaries, layout lifecycle and native metadb metadata.

## v0.4.5-beta (local candidate)

- Discover folder covers through native album art for Quark audio and CUE subsongs.
- Share versioned external artwork across tracks, persist it in a bounded cache, and add missing-cover scan and album refresh commands.
- Match canonically equivalent CUE filenames. Allow explicit repair of a single-file CUE to its unique matching basename in the same directory.

## v0.4.4-beta (local candidate)

- Restore native CUE subsong tags and cached covers with stable cloud paths and valid file stats.
- Keep external CUE playback compatible with foo_cuefixer by confining the file-reference field to the internal CUE input.
- Add an explicit album, disc and track sort in the foobox cloud workspace.
- Extend the missing metadata scan to find saved subsongs without a title or duration.

## v0.4.3-beta (local candidate)

- Commit cloud imports to SQLite before updating the host playlist projection so an interrupted projection can recover on restart.
- Add incremental import recovery, CUE subsong recovery, and a local import report for skipped files and read failures.
- Bypass the playback audio cache during large metadata scans and defer bulk cover reads.
- Introduce stable projected `.qcue` paths for cloud subsongs while retaining native CUE decoding.

## v0.4.2-beta (local candidate)

- Added opt-in concurrent Range scheduling for music with progressive cache blocks, shared foreground and prefetch work, and bounded head-of-line recovery.
- Added current/next audio cache priorities, next-track cache status, and opt-in network diagnostics.
- Retained the original single-reader mode as the default and control.

## v0.4.1-beta (local candidate)

- Resize the foobox browser after JSplitter finishes laying out its children, using the playlist manager's native edge and the parent client height.
- Temporarily hide the dock at sizes that cannot accommodate it, then restore it with the same browser state.
- Refit native controls and list columns after size or DPI changes.
- Extract the checksum-verified SDK with 7-Zip on Windows and make that tool available in GitHub Actions.

## v0.4.0-beta

- Native Quark original-file streaming through foobar2000 and a persistent SQLite workspace.
- Separate local and cloud views via optional foobox integration.
- Native multiselect browser, folder imports and playlist drag-and-drop.
- Background decoder metadata and cover reads, CUE source sharing and ISO visibility.
- Checked v4 snapshots, transactional v5 migration and portable-profile recovery.
- Bounded audio caching and a foobox file-byte cache indicator.
- Project build script creates an independently installable Windows x64 component.

[Verified scope and known limitations](docs/KNOWN_LIMITATIONS.en.md)
