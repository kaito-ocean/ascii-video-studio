# ASCII Video Studio

A macOS desktop app, written in C, that turns videos, images and live camera
input into animated ASCII art and exports the result as MP4, GIF, text frames
or a terminal-playable script.

Built with **raylib** (window, graphics), **raygui** (controls) and **FFmpeg**
(decoding and encoding).

## Features

- Open MP4, MOV, MKV, WebM, GIF, PNG, JPEG, HEIC… (anything FFmpeg reads) with the Open button or by drag-and-drop. The webcam works too.
- Live preview synchronised to the source FPS: play/pause/stop, previous/next frame, timeline seeking, loop
- ASCII settings: columns, rows, lock aspect, character set (UTF-8), presets (Classic, Detailed, Blocks `█▓▒░`, Binary, Minimal), brightness, contrast, gamma, invert
- Effects: color ASCII, Floyd–Steinberg dithering, edge detection with `/ \ | -` characters, sharpen, posterize
- Look: 3 bundled monospace fonts, or load your own .ttf/.otf. Font size, text and background colors, color schemes.
- Export, on a background thread with progress, time left and cancel:
  - **MP4** (H.264 via Apple VideoToolbox or x264). Keeps the source FPS, duration and audio. Audio is copied as-is when the format allows, otherwise converted to AAC. Output size: font-based, 720p, 1080p, 1440p or 4K.
  - **GIF**, with max FPS and max width settings
  - **TXT frames** (one UTF-8 file per frame)
  - **Terminal script** (`sh file.sh` plays the animation, in color if enabled)
- Settings are remembered between launches (`~/Library/Application Support/ASCII Video Studio/settings.ini`)

Keyboard: Space play/pause · Left/Right step · Home stop · Cmd+O open · Cmd+E export

## Requirements (for building)

- macOS with Xcode or the Command Line Tools (clang)
- Homebrew packages: `raylib`, `ffmpeg`, `pkgconf`
- Included in the project: raygui 5.0 (`vendor/raygui/raygui.h`) and the fonts in `assets/fonts/` (SIL Open Font License; license files next to each font)

## Build, test, run

```bash
make            # build build/ascii-video-studio
make run        # build and launch
make samples    # generate test media in samples/ (needed by make test)
make test       # unit tests: engine, decoder, renderer, export
make tools      # terminal tools: build/img2ascii, build/vid2ascii
make app        # build "build/ASCII Video Studio.app" (self-contained)
make dmg        # build build/ASCII-Video-Studio.dmg for sharing
make clean
```

Terminal tools:

```bash
./build/vid2ascii samples/mandelbrot.mov -w 100 -i -p -C   # play in color in the terminal
./build/vid2ascii --camera -w 100 -i -p                    # webcam in the terminal
./build/img2ascii samples/owl.png -w 80 -i
```

Self-test (opens the window for about 2 seconds and saves a screenshot of each tab):

```bash
./build/ascii-video-studio --selftest samples/test_5s.mp4 build/shots/gui
```

## Architecture

```
            ┌──────────── app.c (state, playback clock, change detection) ────────────┐
            │                                                                          │
 file/cam → video.c ──gray/RGB frame──► ascii.c ──AsciiFrame──► render.c ──RGB──► preview texture
            (FFmpeg decode, seek)       (pure C engine)          (CPU glyph atlas)
                                                                    │
 ui.c (raygui panels) edits App fields      export.c (own thread: own decoder, same engine + renderer)
 dialog.c (macOS open/save via osascript)   → H.264 / GIF encoders, audio copy or AAC, TXT, .sh
 prefs.c (settings file)  utils.c (paths, time formatting)
```

| Module | Depends on | Purpose |
|---|---|---|
| `ascii.c` | C library only | Cell averaging, tone curve, sharpen, invert, edges, posterize, dithering, UTF-8 |
| `video.c` | FFmpeg | Open files/camera, decode, convert to GRAY8/RGB24, frame-accurate seeking |
| `render.c` | raylib (font loading only) | Glyph masks; draws frames into RGB or coverage buffers without the GPU |
| `export.c` | FFmpeg, pthreads | MP4/GIF/TXT/terminal export on a background thread |
| `app.c` | all of the above | Owns state; redoes only the work that changed (decode → convert → render → upload) |
| `ui.c` | raygui | Draws the interface, writes user changes into `App` |
| `dialog.c`, `prefs.c`, `utils.c` | POSIX | File dialogs, saved settings, helpers |

Because rendering runs on the CPU, the preview and the export use the same
code, so the exported video looks exactly like the preview.

## Packaging and distribution

`make app` creates a bundle that runs without Homebrew. It copies raylib, FFmpeg
and their dependencies (20 libraries) into `Contents/Frameworks`, rewrites their
load paths to `@rpath`, and signs everything **ad hoc**. That is enough to run it
on your own Mac, or on another Mac after right-click → Open.

To share it widely without Gatekeeper warnings you need:

1. An Apple Developer Program membership and a *Developer ID Application* certificate
2. Signing with the hardened runtime:
   `codesign --force --options runtime --timestamp --sign "Developer ID Application: NAME" <each dylib>`, then the app
3. Notarization: `xcrun notarytool submit build/ASCII-Video-Studio.dmg --keychain-profile PROFILE --wait`
4. Stapling: `xcrun stapler staple build/ASCII-Video-Studio.dmg`

**Licensing note:** Homebrew's FFmpeg is built with GPL components (x264, x265).
If you distribute this bundle, the whole application falls under the GPL. To
avoid that, build FFmpeg yourself without `--enable-gpl` and use the
VideoToolbox encoder (the default in the app). If you plan to share this beyond
personal use, check with your school's IT or administration team about their
software policies.

## Known limitations

- The webcam has to be tested on a Mac with a camera. The first use asks for camera permission (from Terminal when run with `make run`, or from the app itself when bundled).
- Color GIFs use a fixed 252-color palette, so smooth gradients can show banding.
- Custom fonts without some characters show `?` for them. Block characters (`█▓▒░▀▄…`) are always drawn by the app itself.
- The bundle is Apple Silicon only (Homebrew provides arm64 libraries).
