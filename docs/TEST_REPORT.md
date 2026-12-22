# v0.4.0-beta test report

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
