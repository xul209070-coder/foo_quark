# v0.4.0-beta public-release audit

## Result

The proposed public tree is the publish/foo_quark directory generated locally from the working source. It excludes .local, build output, databases, profiles, organizer scripts, Quark handover material, production backups, private history documents, and the old MPV reference project.

The working directory is not a Git checkout. `git rev-parse --show-toplevel` failed, so no local Git history was available for review. A scan of source, scripts, tests and documentation found no real Cookie, signed URL, account ID, private playlist, cloud FID, or personal absolute path. Synthetic IDs and cookies remain in tests and are explicitly synthetic.

## License findings

- The native component is proposed under GPL-3.0-only with the narrow SDK/host linking permission in `COPYRIGHT`.
- The pinned foobox-cn audit revision is GPLv3. Only adapter source is shipped. User-installed foobox panel files and the JSplitter runtime are not redistributed.
- The audited JSplitter repository did not expose a license file or SPDX grant. Its binary is excluded from all packages. Users must obtain it from upstream.
- foobar2000 SDK, pfc and libPPUI notices are copied to `licenses/`. SQLite remains public-domain code from the pinned amalgamation. nlohmann/json is MIT and its notice is copied.
- `THIRD_PARTY_NOTICES.md` records all four researched reference repositories. Their source is not copied into the public tree.

## Package audit

The clean Release package contains only `x64/foo_quark.dll` and six notice files. PE machine type is `0x8664`. The binary contains no tested personal paths, Cookie values, synthetic credentials or user FIDs. The portable component-manager smoke test loaded the package's component in foobar2000 2.25.8 x64.

## Automation

`.github/workflows/build-windows.yml` is a proposed Windows 2022 workflow. It checks out the clean tree, prepares pinned build inputs, enters the x64 MSVC shell, runs CTest and JavaScript tests, then uploads the `.fb2k-component` as an artifact. GitHub-hosted execution was not available in this local audit. The workflow does not upload foobar2000, foobox, JSplitter, FFmpeg or decoder binaries.

## Public release contents

- Source: `src/`
- Optional foobox adapter: `foobox/` and `scripts/install-foobox.ps1`
- Build and test scripts: `scripts/`, `tests/`, `CMakeLists.txt`
- Documentation: Chinese and English README, `docs/`, `CHANGELOG.md`, `THIRD_PARTY_NOTICES.md`, `LICENSE`, `COPYRIGHT`
- Screenshots: `assets/`
- Release artifact produced locally: `dist/foo_quark-v0.4.0-beta.fb2k-component`

Formal GitHub upload remains pending user confirmation.
