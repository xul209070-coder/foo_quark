# Changelog

## v0.4.1-beta (candidate)

- Resize the foobox browser after JSplitter finishes laying out its children, using the playlist manager's native edge and the parent client height.
- Temporarily hide the dock at sizes that cannot accommodate it, then restore it with the same browser state.
- Refit native controls and list columns after size or DPI changes.

## v0.4.0-beta

- Native Quark original-file streaming through foobar2000 and a persistent SQLite workspace.
- Separate local and cloud views via optional foobox integration.
- Native multiselect browser, folder imports and playlist drag-and-drop.
- Background decoder metadata and cover reads, CUE source sharing and ISO visibility.
- Checked v4 snapshots, transactional v5 migration and portable-profile recovery.
- Bounded audio caching and a foobox file-byte cache indicator.
- Project build script creates an independently installable Windows x64 component.

[Verified scope and known limitations](docs/KNOWN_LIMITATIONS.en.md)
