# Third-party notices

The proposed license is GPL-3.0-only, with a narrow foobar2000 SDK and host linking permission for original native component code. The optional foobox adapter is shipped as source. The two parts communicate through local JSON files and host commands. See LICENSE and COPYRIGHT. Upstream notices continue to apply.

| Dependency | Role and evidence | Distribution |
| --- | --- | --- |
| foobar2000 SDK 2026-12-03 | Peter Pawlowski. Read the redistribution terms in licenses/foobar2000-sdk.txt. pfc and libPPUI have separate zlib-style notices. | The original build dynamically uses the host SDK ABI, links SDK/pfc code and includes their notices. Obtain SDK files from upstream. No player binaries are included. |
| SQLite 3.55.0 | Public domain dedication in the official amalgamation source and SQLite copyright page. | Compiled into the plugin. Source retrieved by the pinned setup script. |
| nlohmann/json 3.12.0 | MIT, copyright © 2013–2025 Niels Lohmann. | Its notice accompanies binaries. Header fetched during setup. |
| foobox-cn | Root GPLv3 license at audited revision 4a2d5e0ed8caea5265a6471d8e41d6ddeffb44c8. Compatibility is keyed to script hashes, as fitted upstream releases can differ from that revision. | Only local patch scripts and adapters are shipped. The installer modifies users' own scripts and preserves their original headers. No theme or original panels are bundled. |
| JSplitter | Audited tree e55e9c907458f1dccf649df997bd0dafb65d80ec documents the interface and Spider Monkey Panel origins. An applicable grant for redistributing the JSplitter binary was not established from that tree. | Optional user-supplied runtime. No upstream code, binaries or bundled Mozilla files included. |
| Windows SDK, MSVC runtime and WinHTTP | Microsoft build platform and system APIs. | None bundled. |
| FFmpeg and 7-Zip | External tools used only by test scripts. | None bundled. |

foobox-cn is maintained by dream7180/dreamawake and contributors. The upstream project credits Br3tt and always_beta for playlist panels, Jensen for the album art panel and Asion for search, among others. JSplitter is by dima-lur and identifies TheQwertiest's Spider Monkey Panel as the basis for its script host. Screenshots show these interfaces with synthetic content.

Behavior research included foo_gdrive, fb2k-qobuz, foo_nsync and foo_input_ncm. These were evaluated as references and are absent from the shipped source and binary. The previous mpv-lazy handover stays private. The C++ transport implements the previously validated protocol.

[SDK](https://www.foobar2000.org/SDK) · [SQLite public domain](https://sqlite.org/copyright.html) · [JSON MIT](https://github.com/nlohmann/json/blob/v3.12.0/LICENSE.MIT) · [foobox-cn GPLv3](https://github.com/dream7180/foobox-cn/blob/4a2d5e0ed8caea5265a6471d8e41d6ddeffb44c8/LICENSE) · [JSplitter](https://github.com/dima-lur/jsplitter/tree/e55e9c907458f1dccf649df997bd0dafb65d80ec)
