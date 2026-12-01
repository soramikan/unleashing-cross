# Unleashing Cross

Unleashing Cross is a port in development for macOS and Linux of **Unleashing -
Extra Stream Mixer -**, a streaming mixer that works with OBS Studio.

## Original product

- Name: Unleashing - Extra Stream Mixer - (v1.00)
- Author: 毘沙門天ゆるいこ (YURUICO LAB)
- Distribution: [BOOTH](https://booth.pm/ja/items/9196931) (free download)
- Original platform: Windows 10 / 11 (64bit), OBS Studio 32.0+

## Repository layout

| Path | Contents |
| --- | --- |
| `src/app/` | JUCE desktop app, UI, and audio device integration |
| `src/core/` | Mixer, DSP, synchronization, and audio buffers |
| `src/shared/` | Shared-memory protocol and helpers for the app and OBS plugin |
| `src/obs-plugin/` | OBS audio source and its locale files |
| `src/micrelay/` | Windows virtual microphone relay and setup helper |
| `tests/`, `scripts/`, `tools/` | Upstream tests, build scripts, and development tools |
| `external/` | JUCE, FST, and libobs headers from the upstream source archive |
| `docs/`, `licenses/` | Porting assessment, sample skins, and upstream notices |

## Build status

The Apple Silicon build supports CoreAudio monitoring, mixer tracks, VST2, VST3
and Audio Unit v2 effects, recording and named sessions. Desktop capture and per-app mixing require
macOS 14.2 or later. The macOS [OBS plugin](docs/macos-obs.md) sends the master mix
to OBS Studio. See the [macOS build and verification
results](docs/macos-proof.md), the [feature comparison](docs/macos-feature-audit.md),
and [deferred features](docs/deferred-features.md). The [upstream build
instructions](BUILD.txt) cover Windows.

## License

Copyright (C) 2026 Yuruico Vaisravana. The upstream notice states that the app is
licensed under AGPLv3, its ASIO component under GPLv3, and the OBS plugin under
GPLv2 or later. See [the upstream notice](licenses/NOTICE.txt) for the component
licenses and local dependency patches.
