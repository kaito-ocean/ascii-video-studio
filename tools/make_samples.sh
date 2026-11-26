#!/bin/sh
# Generates the test media used by `make test` in samples/ (git-ignored).
# Run with: make samples
set -e
S=samples
mkdir -p "$S"
Q="-hide_banner -loglevel error -y"

# 5 s, 320x240, 25 fps, keyframe every second, with a 440 Hz tone
ffmpeg $Q -f lavfi -i "testsrc2=size=320x240:rate=25:duration=5" \
          -f lavfi -i "sine=frequency=440:duration=5" \
          -c:v libx264 -pix_fmt yuv420p -g 25 -c:a aac -shortest "$S/test_5s.mp4"

# 3 s, 30000/1001 fps (NTSC rate) with uncompressed PCM audio: MP4 cannot
# hold PCM, so exporting this file exercises audio re-encoding to AAC
ffmpeg $Q -f lavfi -i "testsrc2=size=320x180:rate=30000/1001:duration=3" \
          -f lavfi -i "sine=frequency=660:duration=3" \
          -c:v libx264 -pix_fmt yuv420p -c:a pcm_s16le -shortest "$S/test_pcm.mkv"

# 6 s, 30 fps, no audio, lots of detail
ffmpeg $Q -f lavfi -i "mandelbrot=size=640x360:rate=30" -t 6 \
          -c:v libx264 -pix_fmt yuv420p "$S/mandelbrot.mov"

# A JPEG still image (macOS built-in account picture)
sips -s format jpeg "/Library/User Pictures/Animals/Parrot.heic" --out "$S/parrot.jpg" >/dev/null

# Broken files for error handling tests
head -c 200000 /dev/urandom > "$S/garbage.mp4"
head -c 30000 "$S/test_5s.mp4" > "$S/truncated.mp4"

echo "Samples written to $S/"
