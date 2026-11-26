#!/bin/sh
# Generates test media in samples/ using FFmpeg's built-in sources and macOS's
# built-in account pictures. Run with: make samples
set -e
S=samples
mkdir -p "$S"
Q="-hide_banner -loglevel error -y"

# 5 s, 320x240, 25 fps, keyframe every second, with a 440 Hz tone (used by tests)
ffmpeg $Q -f lavfi -i "testsrc2=size=320x240:rate=25:duration=5" \
          -f lavfi -i "sine=frequency=440:duration=5" \
          -c:v libx264 -pix_fmt yuv420p -g 25 -c:a aac -shortest "$S/test_5s.mp4"

# 3 s, 30000/1001 fps (NTSC rate) with uncompressed PCM audio: MP4 cannot
# hold PCM, so exporting this file exercises audio re-encoding to AAC
ffmpeg $Q -f lavfi -i "testsrc2=size=320x180:rate=30000/1001:duration=3" \
          -f lavfi -i "sine=frequency=660:duration=3" \
          -c:v libx264 -pix_fmt yuv420p -c:a pcm_s16le -shortest "$S/test_pcm.mkv"

ffmpeg $Q -f lavfi -i "mandelbrot=size=640x360:rate=30" -t 6 \
          -c:v libx264 -pix_fmt yuv420p "$S/mandelbrot.mov"

ffmpeg $Q -f lavfi -i "life=size=320x180:rate=15:mold=10:ratio=0.5:death_color=#000000:life_color=#ffffff" \
          -t 4 -c:v libx264 -pix_fmt yuv420p "$S/life.mkv"

ffmpeg $Q -f lavfi -i "testsrc2=size=640x360" -frames:v 1 "$S/testsrc.png"

PICS="/Library/User Pictures/Animals"
sips -s format png  "$PICS/Owl.heic"    --out "$S/owl.png"    >/dev/null
sips -s format png  "$PICS/Zebra.heic"  --out "$S/zebra.png"  >/dev/null
sips -s format jpeg "$PICS/Parrot.heic" --out "$S/parrot.jpg" >/dev/null

# Broken files for error handling tests
head -c 200000 /dev/urandom > "$S/garbage.mp4"
head -c 30000 "$S/test_5s.mp4" > "$S/truncated.mp4"

echo "Samples written to $S/"
