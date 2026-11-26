# ASCII Video Studio

A native macOS app that turns videos, images and live camera input into
animated ASCII art, and exports it as MP4, GIF, text frames or a
terminal-playable script.

- **Interface:** Swift + SwiftUI (native toolbar, inspector, menus, panels, light/dark mode)
- **Engine:** C (conversion, FFmpeg decoding/encoding, CoreText glyph rendering). Swift calls the C functions directly.

## Features

- Open videos and images (MP4, MOV, MKV, WebM, GIF, PNG, JPEG, HEIC… anything FFmpeg reads) with ⌘O, by dragging onto the window, or with Finder's *Open With*. The camera works too.
- Live preview at the source frame rate: play/pause, frame stepping, timeline scrubbing, loop
- **ASCII:** presets (Classic, Detailed, Blocks `█▓▒░`, Binary, Minimal) or your own UTF-8 character set, columns/rows, lock aspect ratio, brightness, contrast, gamma, invert
- **Effects:** color ASCII, Floyd–Steinberg dithering, edge detection with `/ \ | –` characters, sharpen, posterize
- **Style:** any installed monospaced font (SF Mono, Menlo…), 3 bundled fonts, or a .ttf/.otf you add. Font size, text and background color, color schemes.
- **Export** on a background thread with a progress sheet, time left, cancel and *Show in Finder*:
  - MP4 (H.264 via VideoToolbox or x264, up to 4K, original audio kept, or converted to AAC when needed)
  - GIF (frame-rate and width limits)
  - Text frames (one UTF-8 file per frame)
  - Terminal script (`sh file.sh`)
- **Copy Frame as Text** (⇧⌘C). Settings are remembered between launches.

Keyboard: Space play/pause · ←/→ previous/next frame · Home stop · ⌘O open · ⌘E export · ⌘L loop · ⌥⌘I inspector

## Build

Requirements: macOS 27 with Xcode (or the Command Line Tools, which include Swift), plus Homebrew packages `ffmpeg` and `pkgconf`.

```bash
make samples   # test media in samples/ (needed by make test)
make test      # C engine tests: conversion, decoding, rendering, export
make app       # build/ASCII Video Studio.app (self-contained)
make run       # build the app and open it
make dmg       # build/ASCII-Video-Studio.dmg
make tools     # build/vid2ascii (terminal player)
```

Terminal player:

```bash
./build/vid2ascii samples/mandelbrot.mov -w 100 -i -p -C
```

Self-test: opens a file, saves a screenshot of each inspector tab, optionally exports, then quits.

```bash
ASCII_STUDIO_SELFTEST=samples/test_5s.mp4 ASCII_STUDIO_SHOTS=build/shots/test ASCII_STUDIO_EXPORT="$PWD/build/test.mp4" ./build/ascii-video-studio
```

## Project layout

```
app/                SwiftUI interface
  AsciiStudioApp.swift   app entry, menus, keyboard shortcuts, self-test
  ContentView.swift      window: preview, toolbar, transport bar, drag & drop
  InspectorView.swift    ASCII / Effects / Style / Export tabs
  ExportSheet.swift      export progress and result
  Studio.swift           app state; calls the engine and the C export job
  Engine.swift           runs session.c on a background queue, playback timing
  Settings.swift         saved settings, fonts, conversion to C structs
  Bridging.h             C headers visible to Swift
src/                C engine
  ascii.c    pixels → characters (tone, edges, dithering, color…)
  video.c    FFmpeg decoding, seeking, camera
  render.c   CoreText glyph atlas, CPU rendering (preview = export)
  export.c   MP4/GIF/TXT/terminal export on a background thread
  session.c  preview engine used by the app
tests/              C tests
tools/              vid2ascii, icon generator, sample/package/DMG scripts
assets/fonts/       bundled fonts (SIL Open Font License, licenses included)
```

## Distribution

`make app` copies FFmpeg and its dependencies (19 libraries) into the bundle and
signs everything ad hoc. That's enough to run it on your Mac, or on another
Mac after right-click → Open. To share it without Gatekeeper warnings, sign it
with a Developer ID certificate (hardened runtime), notarize it
(`xcrun notarytool submit … --wait`) and staple it (`xcrun stapler staple`).

**Licensing:** Homebrew's FFmpeg includes GPL components (x264, x265), so a
distributed bundle falls under the GPL. To avoid that, build FFmpeg without
`--enable-gpl` and use the VideoToolbox encoder (the default). Before sharing
the app at school, check with your IT/administration team.

## Known limitations

- Requires macOS 27 or later and Apple Silicon (the Homebrew FFmpeg libraries are built for both).
- The camera needs permission the first time. It hasn't been tested on this Mac yet.
- Color GIFs use a fixed palette, so smooth gradients can show banding.
- To open a file from the terminal, use `open -a "build/ASCII Video Studio.app" file.mp4`. Passing the path straight to the executable stops the window from appearing (an AppKit document-launch behaviour).
