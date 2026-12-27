# v0.4.0-beta test report

The [v0.4.6-beta code audit](../CODE_AUDIT.md) includes raw WAV INFO-tag verification, the 2,059-entry catalog repair and the 150% DPI host splitter test.

The [v0.4.4-beta CUE metadata report](CUE_METADATA.md) records the isolated 9,683-entry restart, foo_cuefixer coexistence, playback metadata, cached covers, and native album sorting regressions.

The [v0.4.5-beta artwork report](EXTERNAL_ARTWORK.md) records the bounded external-cover cache, native album-art manager result, and targeted six-file CUE repair.

The [v0.4.2-beta music networking results](MUSIC_NETWORK_TESTS.md) cover the loopback HTTP benchmarks and isolated player tests for the three performance modes.

## v0.4.1-beta candidate and Release verification

- Built the versioned candidate from the public source tree. All four CTest suites and the portable foobar2000 integration stages passed.
- At 100% and 150% Windows DPI, the isolated native foobox test verified the playlist-manager boundary, panel bottom, maximum-list width, sequential resizing, maximize/restore, temporary hide and recovery, palette refresh, scroll retention, multiselect, folder drop to a specific playlist, and playback.
- 125% and 200% are covered by the JS scaling regression test. Native Windows monitors at those scale factors were unavailable in the current display setup.
- A second display at 150% was connected. Moving the same window from the 100% monitor to the 150% monitor and back, including maximize/restore on both, passed. The imported target-list drop also passed on the 150% display.
- GitHub Actions run 51040397953 passed on commit 1d8e41d and uploaded `foo_quark-v0.4.1-beta-x64`. The artifact remains a workflow artifact until its source commit is pushed; the existing v0.4.0 release asset was not modified.

## v0.4.1-beta resize candidate

- Reproduced the old dock remaining visible at its previous dimensions after a short client area was rejected. The old script also skipped native placement when only the rounded dock key matched.
- Measured the dock, playlist manager and splitter HWNDs in an isolated foobox instance. Verified regular size, maximize, restore, temporary collapse, reopening and 22 consecutive resize events. The browser reused the same directory and selection, restored its scroll position when the same viewport returned, and fitted the measured list columns.
- Moved the same portable window between displays set to 100% and 150%. Verified the panel edges, maximize and restore on both displays. Compared column widths in the list control's DPI coordinate space to account for host virtualization.
- Simulated 100%, 125%, 150% and 200% layout metrics in the Node resize regression test. Windows displays at 125% and 200% were not used for the native HWND test.
- With the resized dock on the secondary display, dropped a fixture folder onto the fourth playlist. All ten tracks reached the target, other playlists stayed intact, and the host played an imported fixture through the Quark URI. Dynamic palette changes were verified without recreating the list.

Tests target foobar2000 2.25.8 x64 on Windows using the 2026-12-03 SDK and MSVC v143. The integration harness uses synthetic Quark responses and playable synthetic media. The host decoder is real.

| Check | Coverage |
| --- | --- |
| CTest | Library persistence and migration, bounded cache, Quark transport and CUE text |
| Node | Source filtering, cloud playlist entries, cache ranges and contrast |
| Portable host | Four-stage startup, original byte reads, decoder and seek checks, CUE, metadata, cover and persistence |
| Migration | Legacy-row equality, checked v4 snapshot, idempotent v5 migration, rollback on failure, v4 restore, old-version refusal |
| Optional foobox | Verified installed script baseline, synthetic folder drop at a specified playlist GUID and palette updates |
| Troubleshooting | Identical file local/cloud PCM checks. A fragmented MP4/AAC sample failed in the native decoder and passed after a container-only remux |

SACD ISO decoding, every codec/DSP combination, throttled real networks, other Windows and foobar2000 builds, and arbitrary theme forks are outside these results.

Run the commands in [README.en.md](../README.en.md) to reproduce the synthetic checks.
