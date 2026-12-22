# Beta scope and known limitations

- The tested host is foobar2000 2.25.8 x64 on Windows. Other player versions, x86 and ARM have not been verified.
- Byte access, seeking and URL renewal are implemented by foo_quark. Playback, metadata and artwork support depend on the host's input components.
- Representative CBR/VBR MP3, AAC/M4A, FLAC, 352.8 kHz PCM WAV and external CUE cases were tested. APE, ALAC, DSF, DFF, further channel layouts, DSP chains and physical outputs were not individually tested.
- One cloud object labelled MP3 was fragmented MP4/AAC. The native decoder rejected the original container even under the correct extension. An ordinary M4A remux passed decode and seek with identical AAC payloads. The component does not remux audio.
- ISO files are listed. Remote SACD subsongs, stereo/multichannel area selection and DSD output remain unverified with an actual image.
- The cache strip reports resident source-file byte ranges. This is separate from playback time. Multi-source CUE has no single byte axis.
- foobox integration requires the exact script hashes in the installer. Other foobox and JSplitter revisions are unverified. Menus and scrollbars retain operating-system appearance.
- Quark controls authentication, authorization, membership, throttling, CDN availability and API stability. The component respects account entitlements and access controls.

[Test report](TEST_REPORT.md) · [中文](KNOWN_LIMITATIONS.md)
